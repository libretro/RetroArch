/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rdds.c).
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

/* DirectDraw Surface (.dds) loader.
 *
 * Decodes mip level 0 of block-compressed and simple uncompressed DDS
 * images to a 32bpp buffer, matching the rest of libretro-common's
 * image backends (rpng/rjpeg/rtga/rbmp/rwebp).
 *
 * Supported block-compressed formats:
 *   FourCC 'DXT1'                     -> BC1
 *   FourCC 'DXT2' (premultiplied a)   -> BC2, un-premultiplied on decode
 *   FourCC 'DXT3'                     -> BC2
 *   FourCC 'DXT4' (premultiplied a)   -> BC3, un-premultiplied on decode
 *   FourCC 'DXT5'                     -> BC3
 *   FourCC 'ATI1'/'BC4U'              -> BC4 (R)      [DX10 too]
 *   FourCC 'ATI2'/'BC5U'              -> BC5 (RG)     [DX10 too]
 *   DX10   DXGI_FORMAT_BC6H_UF16/SF16 -> BC6H (HDR RGB, tone-mapped to 8bpp)
 *   DX10   DXGI_FORMAT_BC7_UNORM(_SRGB)-> BC7
 *   (DX10  BC1/BC2/BC3/BC4/BC5 UNORM are accepted as well)
 *
 * There is no 'DXT6'/'DXT7' FourCC: BC6H and BC7 only exist through
 * the DX10 extended header, which this loader parses.
 *
 * The block-decompression core below is adapted (C89-clean, symbols
 * prefixed, binary literals rewritten) from bcdec.h v0.97 by
 * Sergii "iOrange" Kudlai, released into the public domain
 * (MIT / The Unlicense). See https://github.com/iOrange/bcdec .
 *
 * Uncompressed images are accepted when mask-described (DDPF_RGB or
 * DDPF_LUMINANCE) at 8, 16, 24 or 32 bits per pixel with arbitrary channel
 * masks, including packed 16-bit RGB and luminance/alpha layouts.
 * Legacy DDPF_ALPHA A8 textures decode to black RGB with stored alpha.
 * Rows may be tightly packed or use a declared DDSD_PITCH byte stride.
 * DX10 2D UNORM textures also accept RGBA8, BGRA8/BGRX8 (including sRGB
 * variants), RGB10A2, R8/RG8/R16/RG16, A8, B5G6R5, B5G5R5A1 and
 * B4G4R4A4/A4B4G4R4, with unknown, straight, premultiplied or opaque
 * alpha modes.
 * R/RG keep absent colour channels zero; 16-bit channels use their high
 * byte. Premultiplied channels are restored to straight alpha; sRGB
 * samples retain their encoding.
 * R8/RG8/R16/RG16 SNORM use the BC4S/BC5S display bias: zero becomes
 * 128 and absent channels stay neutral. The 8/16-bit minima clamp to
 * -127/-32767; 16-bit samples round to [-127,127] before the 128 bias.
 * DX10 RGBA8/RGBA16 SNORM bias RGB the same way and clip signed alpha
 * to [0,1], or force opaque alpha. Premultiplied RGB is restored before
 * biasing; nonpositive alpha produces neutral RGB in that mode.
 * Legacy Q8W8V8U8 and numeric FOURCC 110 (Q16W16V16U16) use the
 * same signed RGBA preview, with signed Q clipped for alpha.
 * Legacy DDPF_BUMPDUDV V8U8/V16U16 use the same signed RG preview;
 * only their standard two-channel masks and flags are accepted.
 * Legacy L6V5U5/X8L8V8U8 bump-luminance uses signed U/V as biased R/G
 * and unsigned luminance as B, with opaque alpha and unused X ignored.
 * Standard masks/flags are required; 5-bit U/V round to [-127,127].
 * Legacy A2W10V10U10 uses its standard W/V/U masks as R/G/B, rounding
 * signed 10-bit channels to [-127,127] before the 128 preview bias and
 * retaining the unsigned 2-bit alpha. Other masks/flags are rejected.
 * XR-biased RGB10A2 removes its bias/scale and clips to the 8-bit preview
 * range, restoring premultiplied colours before clipping.
 * DX10 R8G8_B8G8/G8R8_G8B8 UNORM share red/blue between two pixels,
 * preserve each green value and produce opaque alpha; width must be even.
 * Legacy RGBG/GRGB FourCCs accept the same layouts.
 * Legacy YUY2/UYVY and DX10 YUY2 decode packed 4:2:2 to opaque RGB.
 * With no DDS colour-matrix metadata, previews assume BT.601 limited
 * range using integer coefficients (298,409,-100,-208,516)/256, rounded
 * and clipped to [0,255]. Each pair shares chroma without interpolation;
 * width must be even. Other matrices and full-range YUV are not selected.
 * DX10 Y210/Y216 use the same preview with little-endian 16-bit Y/U/Y/V
 * words. Y210 ignores each word's low six bits; Y216 uses all bits.
 * Colour conversion retains that precision until final RGB rounding.
 * Legacy Y210/Y216 FourCCs select the same layouts and opaque output.
 * DX10 AYUV/Y410/Y416 decode packed 4:4:4 with stored or opaque alpha.
 * Premultiplied RGB is restored after YUV conversion, before rounding
 * and clipping; zero alpha produces black RGB in that mode.
 * DX10 NV12/P010/P016 decode 4:2:0 Y followed by interleaved U/V, with
 * even width/height, equal plane strides and opaque alpha. A 2x2 pixel
 * group shares chroma without interpolation. P010 ignores low six bits.
 * All six formats use the same BT.601 preview and accept legacy FourCCs.
 * The Y plane includes its final row padding; only final UV row padding
 * may be omitted. Other colour matrices/full-range selection are absent.
 * DX10 R1_UNORM reads MSB-first red bits with zero G/B and opaque alpha;
 * partial final bytes and padded rows are supported.
 * DX10 RGBA16 UNORM and legacy FourCC 36 use each channel's high byte;
 * premultiplied colours are restored at 16-bit precision before output.
 * DX10 R16/RG16 FLOAT and legacy FourCCs 111/112 decode half floats.
 * Negative values and NaNs become zero; positive infinity becomes 65504.
 * Values above 1 use the BC6H image-peak tone map; absent channels stay
 * zero and alpha stays opaque. Both passes are sliced by pixel row.
 * DX10 RGBA16 FLOAT and legacy FourCC 113 retain alpha clipped to [0,1]
 * or force opaque alpha. Premultiplied colours are restored and clamped
 * to 65504 before peak scanning, using stored alpha before its output
 * clipping. Alpha is excluded from that peak.
 * DX10 32-bit FLOAT R/RG/RGB/RGBA and legacy FourCCs 114/115/116 use
 * the same 8-bit HDR preview. Negative values and NaNs become zero;
 * positive infinity becomes max-finite. Premultiplied colour uses unclipped input
 * and alpha before the restored colour is capped at 65504 for tone mapping.
 * DX10 R11G11B10_FLOAT and R9G9B9E5_SHAREDEXP use the same tone-mapped
 * RGB preview with opaque alpha. R11 NaNs become zero and positive
 * infinity becomes 65504; RGB9E5 has no NaN/infinity encodings.
 * GPU-native BC1/2/3/4/5/7 uploads can expose the stored mip chain.
 *
 * What it does not implement: CPU decoding of mip levels beyond 0,
 * cubemap and volume surfaces, texture arrays, palettised uncompressed
 * formats, other uncompressed DXGI formats (including UINT/SINT,
 * typeless, depth/stencil and other video layouts), other legacy
 * bump-map layouts, DX10 uncompressed custom alpha modes, and encoding.
 *
 * NOTE (endianness): on-disk block and header fields use explicit
 * little-endian accessors. Public block decoders write channel bytes;
 * image decoders write packed uint32_t pixels on either byte order. */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

#include <retro_inline.h>
#include <retro_endianness.h>

#include <formats/image.h>
#include <formats/rdds.h>

/* ================================================================== *
 *  Embedded block-decompression core (adapted from bcdec.h, PD/MIT)  *
 * ================================================================== */

/* DDS block payloads are little-endian on disk.  Read every on-disk
 * field through these explicit little-endian accessors so the decoder
 * produces identical results on little- and big-endian hosts (the
 * original bcdec reads used native-endian typed loads). */
#define RDDS_RL16(p) \
   ((unsigned short)(  (unsigned)((const unsigned char*)(p))[0] \
                    | ((unsigned)((const unsigned char*)(p))[1] << 8)))
#define RDDS_RL32(p) \
   (  (unsigned int)((const unsigned char*)(p))[0] \
   | ((unsigned int)((const unsigned char*)(p))[1] << 8) \
   | ((unsigned int)((const unsigned char*)(p))[2] << 16) \
   | ((unsigned int)((const unsigned char*)(p))[3] << 24))
#define RDDS_RL64(p) \
   (  (unsigned long long)RDDS_RL32((const unsigned char*)(p)) \
   | ((unsigned long long)RDDS_RL32((const unsigned char*)(p) + 4) << 32))

/* Inlined into each of its callers whatever the compiler would choose, so
 * that a decoder taking a constant order (RGBA or BGRA) is built for it
 * alone, with no test of the order per block. */
#if defined(_MSC_VER)
#define RDDS_FORCE_INLINE static __forceinline
#elif defined(__GNUC__)
#define RDDS_FORCE_INLINE static INLINE __attribute__((always_inline))
#else
#define RDDS_FORCE_INLINE static INLINE
#endif

/* bgra swaps red/blue in the reference colours. packed selects native
 * uint32_t pixel stores instead of explicit channel-byte stores. */
RDDS_FORCE_INLINE void rdds_bcdec__color_block_order(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int onlyOpaqueMode, int bgra, int packed) {
    unsigned short c0, c1;
    unsigned int refColors[4]; /* 0xAABBGGRR */
    unsigned char* dstColors;
    unsigned int colorIndices;
    int i, j, idx;
    unsigned int r0, g0, b0, r1, g1, b1, r, g, b;

    c0 = RDDS_RL16((const unsigned char*)compressedBlock);
    c1 = RDDS_RL16((const unsigned char*)compressedBlock + 2);

    /* Unpack 565 ref colors */
    r0 = (c0 >> 11) & 0x1F;
    g0 = (c0 >> 5)  & 0x3F;
    b0 =  c0        & 0x1F;

    r1 = (c1 >> 11) & 0x1F;
    g1 = (c1 >> 5)  & 0x3F;
    b1 =  c1        & 0x1F;

    /* Expand 565 ref colors to 888 */
    r = (r0 * 527 + 23) >> 6;
    g = (g0 * 259 + 33) >> 6;
    b = (b0 * 527 + 23) >> 6;
    refColors[0] = 0xFF000000 | (b << 16) | (g << 8) | r;

    r = (r1 * 527 + 23) >> 6;
    g = (g1 * 259 + 33) >> 6;
    b = (b1 * 527 + 23) >> 6;
    refColors[1] = 0xFF000000 | (b << 16) | (g << 8) | r;

    if (c0 > c1 || onlyOpaqueMode) {    /* Standard BC1 mode (also BC3 color block uses ONLY this mode) */
        /* color_2 = 2/3*color_0 + 1/3*color_1
           color_3 = 1/3*color_0 + 2/3*color_1 */
        r = ((2 * r0 + r1) *  351 +   61) >>  7;
        g = ((2 * g0 + g1) * 2763 + 1039) >> 11;
        b = ((2 * b0 + b1) *  351 +   61) >>  7;
        refColors[2] = 0xFF000000 | (b << 16) | (g << 8) | r;

        r = ((r0 + r1 * 2) *  351 +   61) >>  7;
        g = ((g0 + g1 * 2) * 2763 + 1039) >> 11;
        b = ((b0 + b1 * 2) *  351 +   61) >>  7;
        refColors[3] = 0xFF000000 | (b << 16) | (g << 8) | r;
    } else {                            /* Quite rare BC1A mode */
        /* color_2 = 1/2*color_0 + 1/2*color_1;
           color_3 = 0;                         */
        r = ((r0 + r1) * 1053 +  125) >>  8;
        g = ((g0 + g1) * 4145 + 1019) >> 11;
        b = ((b0 + b1) * 1053 +  125) >>  8;
        refColors[2] = 0xFF000000 | (b << 16) | (g << 8) | r;

        refColors[3] = 0x00000000;
    }

    colorIndices = RDDS_RL32((const unsigned char*)compressedBlock + 4);

    if (bgra) {
        for (i = 0; i < 4; ++i)
            refColors[i] = (refColors[i] & 0xFF00FF00u) | ((refColors[i] >> 16) & 0xFFu)
                         | ((refColors[i] & 0xFFu) << 16);
    }

    /* Fill out the decompressed color block */
    dstColors = (unsigned char*)decompressedBlock;
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            idx = colorIndices & 0x03;
            if (packed)
                ((uint32_t*)dstColors)[j] = refColors[idx];
            else {
                dstColors[j * 4 + 0] = (unsigned char)( refColors[idx]        & 0xFF);
                dstColors[j * 4 + 1] = (unsigned char)((refColors[idx] >>  8) & 0xFF);
                dstColors[j * 4 + 2] = (unsigned char)((refColors[idx] >> 16) & 0xFF);
                dstColors[j * 4 + 3] = (unsigned char)((refColors[idx] >> 24) & 0xFF);
            }
            colorIndices >>= 2;
        }

        dstColors += destinationPitch;
    }
}

static void rdds_bcdec__color_block(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int onlyOpaqueMode) {
    rdds_bcdec__color_block_order(compressedBlock, decompressedBlock, destinationPitch, onlyOpaqueMode, 0, 0);
}

static void rdds_bcdec__color_block_bgra(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int onlyOpaqueMode) {
    rdds_bcdec__color_block_order(compressedBlock, decompressedBlock, destinationPitch, onlyOpaqueMode, 1, 0);
}

static void rdds_bcdec__sharp_alpha_block(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    const unsigned char* alpha;
    unsigned char* decompressed;
    int i, j;

    alpha = (const unsigned char*)compressedBlock;
    decompressed = (unsigned char*)decompressedBlock;

    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            decompressed[j * 4] = ((RDDS_RL16(alpha + 2 * i) >> (4 * j)) & 0x0F) * 17;
        }

        decompressed += destinationPitch;
    }
}

static void rdds_bcdec__smooth_alpha_block(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int pixelSize) {
    unsigned char* decompressed;
    unsigned char alpha[8];
    int i, j;
    unsigned long long block, indices;

    block = RDDS_RL64(compressedBlock);
    decompressed = (unsigned char*)decompressedBlock;

    alpha[0] = block & 0xFF;
    alpha[1] = (block >> 8) & 0xFF;

    if (alpha[0] > alpha[1]) {
        /* 6 interpolated alpha values. */
        /* Round to nearest, not truncate: the numerator is non-negative
         * and the divisor odd, so adding half of it before the division
         * is exactly round-half-up. This is what the D3D reference (a
         * real-arithmetic decoder rounded once) produces, and measured
         * against it the ramp is exact where truncation was off by one
         * on a quarter of the values. */
        alpha[2] = (6 * alpha[0] +     alpha[1] + 3) / 7;   /* 6/7*alpha_0 + 1/7*alpha_1 */
        alpha[3] = (5 * alpha[0] + 2 * alpha[1] + 3) / 7;   /* 5/7*alpha_0 + 2/7*alpha_1 */
        alpha[4] = (4 * alpha[0] + 3 * alpha[1] + 3) / 7;   /* 4/7*alpha_0 + 3/7*alpha_1 */
        alpha[5] = (3 * alpha[0] + 4 * alpha[1] + 3) / 7;   /* 3/7*alpha_0 + 4/7*alpha_1 */
        alpha[6] = (2 * alpha[0] + 5 * alpha[1] + 3) / 7;   /* 2/7*alpha_0 + 5/7*alpha_1 */
        alpha[7] = (    alpha[0] + 6 * alpha[1] + 3) / 7;   /* 1/7*alpha_0 + 6/7*alpha_1 */
    }
    else {
        /* 4 interpolated alpha values. */
        alpha[2] = (4 * alpha[0] +     alpha[1] + 2) / 5;   /* 4/5*alpha_0 + 1/5*alpha_1 */
        alpha[3] = (3 * alpha[0] + 2 * alpha[1] + 2) / 5;   /* 3/5*alpha_0 + 2/5*alpha_1 */
        alpha[4] = (2 * alpha[0] + 3 * alpha[1] + 2) / 5;   /* 2/5*alpha_0 + 3/5*alpha_1 */
        alpha[5] = (    alpha[0] + 4 * alpha[1] + 2) / 5;   /* 1/5*alpha_0 + 4/5*alpha_1 */
        alpha[6] = 0x00;
        alpha[7] = 0xFF;
    }

    indices = block >> 16;
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            decompressed[j * pixelSize] = alpha[indices & 0x07];
            indices >>= 3;
        }

        decompressed += destinationPitch;
    }
}

#ifdef BCDEC_BC4BC5_PRECISE
static void rdds_bcdec__bc4_block(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int pixelSize, int isSigned) {
    signed char* sblock;
    unsigned char* ublock;
    int alpha[8];
    int i, j;
    unsigned long long block, indices;

    static int aWeights4[4] = { 13107, 26215, 39321, 52429 };
    static int aWeights6[6] = { 9363, 18724, 28086, 37450, 46812, 56173 };

    block = RDDS_RL64(compressedBlock);

    if (isSigned) {
        alpha[0] = (char)(block & 0xFF);
        alpha[1] = (char)((block >> 8) & 0xFF);
        if (alpha[0] < -127) alpha[0] = -127;     /* -128 clamps to -127 */
        if (alpha[1] < -127) alpha[1] = -127;     /* -128 clamps to -127 */
    } else {
        alpha[0] = block & 0xFF;
        alpha[1] = (block >> 8) & 0xFF;
    }

    if (alpha[0] > alpha[1]) {
        /* 6 interpolated alpha values. */
        alpha[2] = (aWeights6[5] * alpha[0] + aWeights6[0] * alpha[1] + 32768) >> 16;   /* 6/7*alpha_0 + 1/7*alpha_1 */
        alpha[3] = (aWeights6[4] * alpha[0] + aWeights6[1] * alpha[1] + 32768) >> 16;   /* 5/7*alpha_0 + 2/7*alpha_1 */
        alpha[4] = (aWeights6[3] * alpha[0] + aWeights6[2] * alpha[1] + 32768) >> 16;   /* 4/7*alpha_0 + 3/7*alpha_1 */
        alpha[5] = (aWeights6[2] * alpha[0] + aWeights6[3] * alpha[1] + 32768) >> 16;   /* 3/7*alpha_0 + 4/7*alpha_1 */
        alpha[6] = (aWeights6[1] * alpha[0] + aWeights6[4] * alpha[1] + 32768) >> 16;   /* 2/7*alpha_0 + 5/7*alpha_1 */
        alpha[7] = (aWeights6[0] * alpha[0] + aWeights6[5] * alpha[1] + 32768) >> 16;   /* 1/7*alpha_0 + 6/7*alpha_1 */
    } else {
        /* 4 interpolated alpha values. */
        alpha[2] = (aWeights4[3] * alpha[0] + aWeights4[0] * alpha[1] + 32768) >> 16;   /* 4/5*alpha_0 + 1/5*alpha_1 */
        alpha[3] = (aWeights4[2] * alpha[0] + aWeights4[1] * alpha[1] + 32768) >> 16;   /* 3/5*alpha_0 + 2/5*alpha_1 */
        alpha[4] = (aWeights4[1] * alpha[0] + aWeights4[2] * alpha[1] + 32768) >> 16;   /* 2/5*alpha_0 + 3/5*alpha_1 */
        alpha[5] = (aWeights4[0] * alpha[0] + aWeights4[3] * alpha[1] + 32768) >> 16;   /* 1/5*alpha_0 + 4/5*alpha_1 */
        alpha[6] = isSigned ? -127 :   0;
        alpha[7] = isSigned ?  127 : 255;
    }

    indices = block >> 16;
    if (isSigned) {
        sblock = (signed char*)decompressedBlock;
        for (i = 0; i < 4; ++i) {
            for (j = 0; j < 4; ++j) {
                sblock[j * pixelSize] = (signed char)alpha[indices & 0x07];
                indices >>= 3;
            }
            sblock += destinationPitch;
        }
    } else {
        ublock = (unsigned char*)decompressedBlock;
        for (i = 0; i < 4; ++i) {
            for (j = 0; j < 4; ++j) {
                ublock[j * pixelSize] = (unsigned char)alpha[indices & 0x07];
                indices >>= 3;
            }
            ublock += destinationPitch;
        }
    }
}

static void rdds_bcdec__bc4_block_float(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int pixelSize, int isSigned) {
    float* decompressed;
    float alpha[8];
    int i, j;
    unsigned long long block, indices;

    block = RDDS_RL64(compressedBlock);
    decompressed = (float*)decompressedBlock;

    if (isSigned) {
        alpha[0] = (float)((char)(block & 0xFF)) / 127.0f;
        alpha[1] = (float)((char)((block >> 8) & 0xFF)) / 127.0f;
        if (alpha[0] < -1.0f) alpha[0] = -1.0f;     /* -128 clamps to -127 */
        if (alpha[1] < -1.0f) alpha[1] = -1.0f;     /* -128 clamps to -127 */
    } else {
        alpha[0] = (float)(block & 0xFF) / 255.0f;
        alpha[1] = (float)((block >> 8) & 0xFF) / 255.0f;
    }

    if (alpha[0] > alpha[1]) {
        /* 6 interpolated alpha values. */
        alpha[2] = (6.0f * alpha[0] +        alpha[1]) / 7.0f;   /* 6/7*alpha_0 + 1/7*alpha_1 */
        alpha[3] = (5.0f * alpha[0] + 2.0f * alpha[1]) / 7.0f;   /* 5/7*alpha_0 + 2/7*alpha_1 */
        alpha[4] = (4.0f * alpha[0] + 3.0f * alpha[1]) / 7.0f;   /* 4/7*alpha_0 + 3/7*alpha_1 */
        alpha[5] = (3.0f * alpha[0] + 4.0f * alpha[1]) / 7.0f;   /* 3/7*alpha_0 + 4/7*alpha_1 */
        alpha[6] = (2.0f * alpha[0] + 5.0f * alpha[1]) / 7.0f;   /* 2/7*alpha_0 + 5/7*alpha_1 */
        alpha[7] = (       alpha[0] + 6.0f * alpha[1]) / 7.0f;   /* 1/7*alpha_0 + 6/7*alpha_1 */
    } else {
        /* 4 interpolated alpha values. */
        alpha[2] = (4.0f * alpha[0] +        alpha[1]) / 5.0f;   /* 4/5*alpha_0 + 1/5*alpha_1 */
        alpha[3] = (3.0f * alpha[0] + 2.0f * alpha[1]) / 5.0f;   /* 3/5*alpha_0 + 2/5*alpha_1 */
        alpha[4] = (2.0f * alpha[0] + 3.0f * alpha[1]) / 5.0f;   /* 2/5*alpha_0 + 3/5*alpha_1 */
        alpha[5] = (       alpha[0] + 4.0f * alpha[1]) / 5.0f;   /* 1/5*alpha_0 + 4/5*alpha_1 */
        alpha[6] = isSigned ? -1.0f : 0.0f;
        alpha[7] = 1.0f;
    }

    indices = block >> 16;
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            decompressed[j * pixelSize] = alpha[indices & 0x07];
            indices >>= 3;
        }
        decompressed += destinationPitch;
    }
}
#endif /* BCDEC_BC4BC5_PRECISE */

typedef struct rdds_bcdec__bitstream {
    unsigned long long low;
    unsigned long long high;
} rdds_bcdec__bitstream_t;

static int rdds_bcdec__bitstream_read_bits(rdds_bcdec__bitstream_t* bstream, int numBits) {
    unsigned int mask = (1 << numBits) - 1;
    /* Read the low N bits */
    unsigned int bits = (bstream->low & mask);

    bstream->low >>= numBits;
    /* Put the low N bits of "high" into the high 64-N bits of "low". */
    bstream->low |= (bstream->high & mask) << (sizeof(bstream->high) * 8 - numBits);
    bstream->high >>= numBits;
    
    return bits;
}

static int rdds_bcdec__bitstream_read_bit(rdds_bcdec__bitstream_t* bstream) {
    return rdds_bcdec__bitstream_read_bits(bstream, 1);
}

/*  reversed bits pulling, used in BC6H decoding
    why ?? just why ??? */
static int rdds_bcdec__bitstream_read_bits_r(rdds_bcdec__bitstream_t* bstream, int numBits) {
    int bits = rdds_bcdec__bitstream_read_bits(bstream, numBits);
    /* Reverse the bits. */
    int result = 0;
    while (numBits--) {
        result <<= 1;
        result |= (bits & 1);
        bits >>= 1;
    }
    return result;
}



static void rdds_bcdec_bc1(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    rdds_bcdec__color_block(compressedBlock, decompressedBlock, destinationPitch, 0);
}

static void rdds_bcdec_bc2(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    rdds_bcdec__color_block(((char*)compressedBlock) + 8, decompressedBlock, destinationPitch, 1);
    rdds_bcdec__sharp_alpha_block(compressedBlock, ((char*)decompressedBlock) + 3, destinationPitch);
}

static void rdds_bcdec_bc3(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    rdds_bcdec__color_block(((char*)compressedBlock) + 8, decompressedBlock, destinationPitch, 1);
    rdds_bcdec__smooth_alpha_block(compressedBlock, ((char*)decompressedBlock) + 3, destinationPitch, 4);
}

/* The same, B,G,R,A in memory: alpha stays the fourth byte */
static void rdds_bcdec_bc1_bgra(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    rdds_bcdec__color_block_bgra(compressedBlock, decompressedBlock, destinationPitch, 0);
}

static void rdds_bcdec_bc2_bgra(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    rdds_bcdec__color_block_bgra(((char*)compressedBlock) + 8, decompressedBlock, destinationPitch, 1);
    rdds_bcdec__sharp_alpha_block(compressedBlock, ((char*)decompressedBlock) + 3, destinationPitch);
}

static void rdds_bcdec_bc3_bgra(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    rdds_bcdec__color_block_bgra(((char*)compressedBlock) + 8, decompressedBlock, destinationPitch, 1);
    rdds_bcdec__smooth_alpha_block(compressedBlock, ((char*)decompressedBlock) + 3, destinationPitch, 4);
}

#ifdef BCDEC_BC4BC5_PRECISE
static void rdds_bcdec_bc4_float(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int isSigned) {
    rdds_bcdec__bc4_block_float(compressedBlock, decompressedBlock, destinationPitch, 1, isSigned);
}

static void rdds_bcdec_bc5_float(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int isSigned) {
    rdds_bcdec__bc4_block_float(compressedBlock, decompressedBlock, destinationPitch, 2, isSigned);
    rdds_bcdec__bc4_block_float(((char*)compressedBlock) + 8, ((float*)decompressedBlock) + 1, destinationPitch, 2, isSigned);
}
#endif /* BCDEC_BC4BC5_PRECISE */

/* Sign-extend the low 'bits' of val.  The usual shift form,
   (val << (32 - bits)) >> (32 - bits), shifts a positive value into the
   sign bit, which is undefined behaviour and which UBSan reports; this
   does the same job in unsigned arithmetic.  'bits' comes from the BC6H
   endpoint precision tables and is 4..16, so the negated magnitude
   below stays far from INT_MIN. */
static int rdds_bcdec__extend_sign(int val, int bits) {
    unsigned mask = (1u << bits) - 1u;
    unsigned sign = 1u << (bits - 1);
    unsigned v    = (unsigned)val & mask;
    if (v & sign)
        return -(int)(mask - v + 1u);
    return (int)v;
}

static int rdds_bcdec__transform_inverse(int val, int a0, int bits, int isSigned) {
    /* If the precision of A0 is "p" bits, then the transform algorithm is:
       B0 = (B0 + A0) & ((1 << p) - 1) */
    val = (val + a0) & ((1 << bits) - 1);
    if (isSigned) {
        val = rdds_bcdec__extend_sign(val, bits);
    }
    return val;
}

/* pretty much copy-paste from documentation */
static int rdds_bcdec__unquantize(int val, int bits, int isSigned) {
    int unq, s = 0;

    if (!isSigned) {
        if (bits >= 15) {
            unq = val;
        } else if (!val) {
            unq = 0;
        } else if (val == ((1 << bits) - 1)) {
            unq = 0xFFFF;
        } else {
            unq = ((val << 16) + 0x8000) >> bits;
        }
    } else {
        if (bits >= 16) {
            unq = val;
        } else {
            if (val < 0) {
                s = 1;
                val = -val;
            }

            if (val == 0) {
                unq = 0;
            } else if (val >= ((1 << (bits - 1)) - 1)) {
                unq = 0x7FFF;
            } else {
                unq = ((val << 15) + 0x4000) >> (bits - 1);
            }

            if (s) {
                unq = -unq;
            }
        }
    }
    return unq;
}

static int rdds_bcdec__interpolate(int a, int b, int* weights, int index) {
    return (a * (64 - weights[index]) + b * weights[index] + 32) >> 6;
}

static unsigned short rdds_bcdec__finish_unquantize(int val, int isSigned) {
    int s;

    if (!isSigned) {
        return (unsigned short)((val * 31) >> 6);                   /* scale the magnitude by 31 / 64 */
    } else {
        val = (val < 0) ? -(((-val) * 31) >> 5) : (val * 31) >> 5;  /* scale the magnitude by 31 / 32 */
        s = 0;
        if (val < 0) {
            s = 0x8000;
            val = -val;
        }
        return (unsigned short)(s | val);
    }
}

/* modified half_to_float_fast4 from https://gist.github.com/rygorous/2144712 */
static float rdds_bcdec__half_to_float_quick(unsigned short half) {
    typedef union {
        unsigned int u;
        float f;
    } FP32;

    static const FP32 magic = { 113 << 23 };
    static const unsigned int shifted_exp = 0x7c00 << 13;   /* exponent mask after shift */
    FP32 o;
    unsigned int exp;

    o.u = (half & 0x7fff) << 13;                            /* exponent/mantissa bits */
    exp = shifted_exp & o.u;                                /* just the exponent */
    o.u += (127 - 15) << 23;                                /* exponent adjust */

    /* handle exponent special cases */
    if (exp == shifted_exp) {                               /* Inf/NaN? */
        o.u += (128 - 16) << 23;                            /* extra exp adjust */
    } else if (exp == 0) {                                  /* Zero/Denormal? */
        o.u += 1 << 23;                                     /* extra exp adjust */
        o.f -= magic.f;                                     /* renormalize */
    }

    /* Unsigned: 'half' promotes to int, so (half & 0x8000) << 16 shifts
       0x8000 into the sign bit of an int, which is undefined and which
       UBSan reports.  The value wanted is the unsigned 0x80000000. */
    o.u |= (unsigned int)(half & 0x8000) << 16;             /* sign bit */
    return o.f;
}

/* The BC6H block decoder.  With 'peak' NULL it writes the 16 texels as
   halves.  With 'peak' set it writes nothing and raises *peak to the
   largest float channel value of the texels inside cols x rows (the
   part of an edge block within the image): every texel of a subset lies
   on its endpoints' line, and interpolate, finish_unquantize and the
   half-to-float conversion are all monotonic in the weight, so a
   subset's largest value is at the smallest or the largest index its
   texels use.  Two candidates per subset instead of 16 decoded texels,
   and the same answer.  Inlined into both wrappers, so the decode path
   keeps no test of 'peak'. */
static INLINE void rdds_bcdec__bc6h_block(const void* compressedBlock,
      void* decompressedBlock, int destinationPitch, int isSigned,
      float* peak, int cols, int rows) {
    static char actual_bits_count[4][14] = {
        { 10, 7, 11, 11, 11, 9, 8, 8, 8, 6, 10, 11, 12, 16 },   /*  W */
        {  5, 6,  5,  4,  4, 5, 6, 5, 5, 6, 10,  9,  8,  4 },   /* dR */
        {  5, 6,  4,  5,  4, 5, 5, 6, 5, 6, 10,  9,  8,  4 },   /* dG */
        {  5, 6,  4,  4,  5, 5, 5, 5, 6, 6, 10,  9,  8,  4 }    /* dB */
    };

    /* There are 32 possible partition sets for a two-region tile.
       Each 4x4 block represents a single shape.
       Here also every fix-up index has MSB bit set. */
    static unsigned char partition_sets[32][4][4] = {
        { {128, 0,   1, 1}, {0, 0, 1, 1}, {  0, 0, 1, 1}, {0, 0, 1, 129} },   /*  0 */
        { {128, 0,   0, 1}, {0, 0, 0, 1}, {  0, 0, 0, 1}, {0, 0, 0, 129} },   /*  1 */
        { {128, 1,   1, 1}, {0, 1, 1, 1}, {  0, 1, 1, 1}, {0, 1, 1, 129} },   /*  2 */
        { {128, 0,   0, 1}, {0, 0, 1, 1}, {  0, 0, 1, 1}, {0, 1, 1, 129} },   /*  3 */
        { {128, 0,   0, 0}, {0, 0, 0, 1}, {  0, 0, 0, 1}, {0, 0, 1, 129} },   /*  4 */
        { {128, 0,   1, 1}, {0, 1, 1, 1}, {  0, 1, 1, 1}, {1, 1, 1, 129} },   /*  5 */
        { {128, 0,   0, 1}, {0, 0, 1, 1}, {  0, 1, 1, 1}, {1, 1, 1, 129} },   /*  6 */
        { {128, 0,   0, 0}, {0, 0, 0, 1}, {  0, 0, 1, 1}, {0, 1, 1, 129} },   /*  7 */
        { {128, 0,   0, 0}, {0, 0, 0, 0}, {  0, 0, 0, 1}, {0, 0, 1, 129} },   /*  8 */
        { {128, 0,   1, 1}, {0, 1, 1, 1}, {  1, 1, 1, 1}, {1, 1, 1, 129} },   /*  9 */
        { {128, 0,   0, 0}, {0, 0, 0, 1}, {  0, 1, 1, 1}, {1, 1, 1, 129} },   /* 10 */
        { {128, 0,   0, 0}, {0, 0, 0, 0}, {  0, 0, 0, 1}, {0, 1, 1, 129} },   /* 11 */
        { {128, 0,   0, 1}, {0, 1, 1, 1}, {  1, 1, 1, 1}, {1, 1, 1, 129} },   /* 12 */
        { {128, 0,   0, 0}, {0, 0, 0, 0}, {  1, 1, 1, 1}, {1, 1, 1, 129} },   /* 13 */
        { {128, 0,   0, 0}, {1, 1, 1, 1}, {  1, 1, 1, 1}, {1, 1, 1, 129} },   /* 14 */
        { {128, 0,   0, 0}, {0, 0, 0, 0}, {  0, 0, 0, 0}, {1, 1, 1, 129} },   /* 15 */
        { {128, 0,   0, 0}, {1, 0, 0, 0}, {  1, 1, 1, 0}, {1, 1, 1, 129} },   /* 16 */
        { {128, 1, 129, 1}, {0, 0, 0, 1}, {  0, 0, 0, 0}, {0, 0, 0,   0} },   /* 17 */
        { {128, 0,   0, 0}, {0, 0, 0, 0}, {129, 0, 0, 0}, {1, 1, 1,   0} },   /* 18 */
        { {128, 1, 129, 1}, {0, 0, 1, 1}, {  0, 0, 0, 1}, {0, 0, 0,   0} },   /* 19 */
        { {128, 0, 129, 1}, {0, 0, 0, 1}, {  0, 0, 0, 0}, {0, 0, 0,   0} },   /* 20 */
        { {128, 0,   0, 0}, {1, 0, 0, 0}, {129, 1, 0, 0}, {1, 1, 1,   0} },   /* 21 */
        { {128, 0,   0, 0}, {0, 0, 0, 0}, {129, 0, 0, 0}, {1, 1, 0,   0} },   /* 22 */
        { {128, 1,   1, 1}, {0, 0, 1, 1}, {  0, 0, 1, 1}, {0, 0, 0, 129} },   /* 23 */
        { {128, 0, 129, 1}, {0, 0, 0, 1}, {  0, 0, 0, 1}, {0, 0, 0,   0} },   /* 24 */
        { {128, 0,   0, 0}, {1, 0, 0, 0}, {129, 0, 0, 0}, {1, 1, 0,   0} },   /* 25 */
        { {128, 1, 129, 0}, {0, 1, 1, 0}, {  0, 1, 1, 0}, {0, 1, 1,   0} },   /* 26 */
        { {128, 0, 129, 1}, {0, 1, 1, 0}, {  0, 1, 1, 0}, {1, 1, 0,   0} },   /* 27 */
        { {128, 0,   0, 1}, {0, 1, 1, 1}, {129, 1, 1, 0}, {1, 0, 0,   0} },   /* 28 */
        { {128, 0,   0, 0}, {1, 1, 1, 1}, {129, 1, 1, 1}, {0, 0, 0,   0} },   /* 29 */
        { {128, 1, 129, 1}, {0, 0, 0, 1}, {  1, 0, 0, 0}, {1, 1, 1,   0} },   /* 30 */
        { {128, 0, 129, 1}, {1, 0, 0, 1}, {  1, 0, 0, 1}, {1, 1, 0,   0} }    /* 31 */
    };

    static int aWeight3[8] = { 0, 9, 18, 27, 37, 46, 55, 64 };
    static int aWeight4[16] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

    rdds_bcdec__bitstream_t bstream;
    int mode, partition, numPartitions, i, j, partitionSet, indexBits, index, ep_i, actualBits0Mode;
    int r[4], g[4], b[4];       /* wxyz */
    unsigned short* decompressed;
    int* weights;

    decompressed = (unsigned short*)decompressedBlock;

    bstream.low  = RDDS_RL64((const unsigned char*)compressedBlock);
    bstream.high = RDDS_RL64((const unsigned char*)compressedBlock + 8);

    r[0] = r[1] = r[2] = r[3] = 0;
    g[0] = g[1] = g[2] = g[3] = 0;
    b[0] = b[1] = b[2] = b[3] = 0;

    mode = rdds_bcdec__bitstream_read_bits(&bstream, 2);
    if (mode > 1) {
        mode |= (rdds_bcdec__bitstream_read_bits(&bstream, 3) << 2);
    }

    /* modes >= 11 (10 in my code) are using 0 one, others will read it from the bitstream */
    partition = 0;

    switch (mode) {
        /* mode 1 */
        case 0x00: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 75 bits (10.555, 10.555, 10.555) */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rx[4:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* gx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* bx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* ry[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rz[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 0;
        } break;

        /* mode 2 */
        case 0x01: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 75 bits (7666, 7666, 7666) */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* gy[5]   */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* gz[5]   */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 7);        /* rw[6:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 7);        /* gw[6:0] */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* by[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 7);        /* bw[6:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* bz[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rx[5:0] */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* gx[5:0] */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* bx[5:0] */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* ry[5:0] */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rz[5:0] */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 1;
        } break;

        /* mode 3 */
        case 0x02: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (11.555, 11.444, 11.444) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rx[4:0] */
            r[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* rw[10]  */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gx[3:0] */
            g[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* gw[10]  */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* bx[3:0] */
            b[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* bw[10]  */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* ry[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rz[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 2;
        } break;

        /* mode 4 */
        case 0x06: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (11.444, 11.555, 11.444) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* rx[3:0] */
            r[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* rw[10]  */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* gx[4:0] */
            g[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* gw[10]  */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* bx[3:0] */
            b[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* bw[10]  */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* ry[3:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* rz[3:0] */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 3;
        } break;

        /* mode 5 */
        case 0x0A: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (11.444, 11.444, 11.555) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* rx[3:0] */
            r[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* rw[10]  */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gx[3:0] */
            g[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* gw[10]  */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* bx[4:0] */
            b[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* bw[10]  */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* ry[3:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* rz[3:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */ 
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 4;
        } break;

        /* mode 6 */
        case 0x0E: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (9555, 9555, 9555) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 9);        /* rw[8:0] */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 9);        /* gw[8:0] */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 9);        /* bw[8:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rx[4:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* gx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gx[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* bx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* ry[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rz[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 5;
        } break;

        /* mode 7 */
        case 0x12: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (8666, 8555, 8555) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* rw[7:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* gw[7:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* bw[7:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rx[5:0] */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* gx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* bx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* ry[5:0] */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rz[5:0] */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 6;
        } break;

        /* mode 8 */
        case 0x16: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (8555, 8666, 8555) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* rw[7:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* gw[7:0] */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* gy[5]   */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* bw[7:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* gz[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rx[4:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* gx[5:0] */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* zx[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* bx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* ry[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rz[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 7;
        } break;

        /* mode 9 */
        case 0x1A: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (8555, 8555, 8666) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* rw[7:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* gw[7:0] */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* by[5]   */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* bw[7:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* bz[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* bw[4:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* gx[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* bx[5:0] */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* ry[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 5);        /* rz[4:0] */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 8;
        } break;

        /* mode 10 */
        case 0x1E: {
            /* Partitition indices: 46 bits
               Partition: 5 bits
               Color Endpoints: 72 bits (6666, 6666, 6666) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rw[5:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gz[4]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream);            /* bz[0]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 1;       /* bz[1]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* by[4]   */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* gw[5:0] */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* gy[5]   */
            b[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* by[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 2;       /* bz[2]   */
            g[2] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* gy[4]   */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* bw[5:0] */
            g[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* gz[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 3;       /* bz[3]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 5;       /* bz[5]   */
            b[3] |= rdds_bcdec__bitstream_read_bit(&bstream) << 4;       /* bz[4]   */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rx[5:0] */
            g[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gy[3:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* gx[5:0] */
            g[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gz[3:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* bx[5:0] */
            b[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* by[3:0] */
            r[2] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* ry[5:0] */
            r[3] |= rdds_bcdec__bitstream_read_bits(&bstream, 6);        /* rz[5:0] */
            partition = rdds_bcdec__bitstream_read_bits(&bstream, 5);    /* d[4:0]  */
            mode = 9;
        } break;

        /* mode 11 */
        case 0x03: {
            /* Partitition indices: 63 bits
               Partition: 0 bits
               Color Endpoints: 60 bits (10.10, 10.10, 10.10) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rx[9:0] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gx[9:0] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bx[9:0] */
            mode = 10;
        } break;

        /* mode 12 */
        case 0x07: {
            /* Partitition indices: 63 bits
               Partition: 0 bits
               Color Endpoints: 60 bits (11.9, 11.9, 11.9) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 9);        /* rx[8:0] */
            r[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* rw[10]  */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 9);        /* gx[8:0] */
            g[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* gw[10]  */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 9);        /* bx[8:0] */
            b[0] |= rdds_bcdec__bitstream_read_bit(&bstream) << 10;      /* bw[10]  */
            mode = 11;
        } break;

        /* mode 13 */
        case 0x0B: {
            /* Partitition indices: 63 bits
               Partition: 0 bits
               Color Endpoints: 60 bits (12.8, 12.8, 12.8) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* rx[7:0] */
            r[0] |= rdds_bcdec__bitstream_read_bits_r(&bstream, 2) << 10;/* rx[10:11] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* gx[7:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits_r(&bstream, 2) << 10;/* gx[10:11] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 8);        /* bx[7:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits_r(&bstream, 2) << 10;/* bx[10:11] */
            mode = 12;
        } break;

        /* mode 14 */
        case 0x0F: {
            /* Partitition indices: 63 bits
               Partition: 0 bits
               Color Endpoints: 60 bits (16.4, 16.4, 16.4) */
            r[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* rw[9:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* gw[9:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits(&bstream, 10);       /* bw[9:0] */
            r[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* rx[3:0] */
            r[0] |= rdds_bcdec__bitstream_read_bits_r(&bstream, 6) << 10;/* rw[10:15] */
            g[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* gx[3:0] */
            g[0] |= rdds_bcdec__bitstream_read_bits_r(&bstream, 6) << 10;/* gw[10:15] */
            b[1] |= rdds_bcdec__bitstream_read_bits(&bstream, 4);        /* bx[3:0] */
            b[0] |= rdds_bcdec__bitstream_read_bits_r(&bstream, 6) << 10;/* bw[10:15] */
            mode = 13;
        } break;

        default: {
            /* Modes 10011, 10111, 11011, and 11111 (not shown) are reserved.
               Do not use these in your encoder. If the hardware is passed blocks
               with one of these modes specified, the resulting decompressed block
               must contain all zeroes in all channels except for the alpha channel. */
            if (peak)
                return;     /* zeroes never raise a peak that starts at 0 */
            for (i = 0; i < 4; ++i) {
                for (j = 0; j < 4; ++j) {
                    decompressed[j * 3 + 0] = 0;
                    decompressed[j * 3 + 1] = 0;
                    decompressed[j * 3 + 2] = 0;
                }
                decompressed += destinationPitch;
            }

            return;
        }
    }

    numPartitions = (mode >= 10) ? 0 : 1;

    actualBits0Mode = actual_bits_count[0][mode];
    if (isSigned) {
        r[0] = rdds_bcdec__extend_sign(r[0], actualBits0Mode);
        g[0] = rdds_bcdec__extend_sign(g[0], actualBits0Mode);
        b[0] = rdds_bcdec__extend_sign(b[0], actualBits0Mode);
    }

    /* Mode 11 (like Mode 10) does not use delta compression,
       and instead stores both color endpoints explicitly.  */
    if ((mode != 9 && mode != 10) || isSigned) {
        for (i = 1; i < (numPartitions + 1) * 2; ++i) {
            r[i] = rdds_bcdec__extend_sign(r[i], actual_bits_count[1][mode]);
            g[i] = rdds_bcdec__extend_sign(g[i], actual_bits_count[2][mode]);
            b[i] = rdds_bcdec__extend_sign(b[i], actual_bits_count[3][mode]);
        }
    }

    if (mode != 9 && mode != 10) {
        for (i = 1; i < (numPartitions + 1) * 2; ++i) {
            r[i] = rdds_bcdec__transform_inverse(r[i], r[0], actualBits0Mode, isSigned);
            g[i] = rdds_bcdec__transform_inverse(g[i], g[0], actualBits0Mode, isSigned);
            b[i] = rdds_bcdec__transform_inverse(b[i], b[0], actualBits0Mode, isSigned);
        }
    }

    for (i = 0; i < (numPartitions + 1) * 2; ++i) {
        r[i] = rdds_bcdec__unquantize(r[i], actualBits0Mode, isSigned);
        g[i] = rdds_bcdec__unquantize(g[i], actualBits0Mode, isSigned);
        b[i] = rdds_bcdec__unquantize(b[i], actualBits0Mode, isSigned);
    }

    weights = (mode >= 10) ? aWeight4 : aWeight3;
    if (peak) {
        int lo[2] = { 16, 16 }, hi[2] = { -1, -1 }, s, k;
        float best = *peak;
        for (i = 0; i < 4; ++i) {
            for (j = 0; j < 4; ++j) {
                partitionSet = (mode >= 10) ? ((i|j) ? 0 : 128) : partition_sets[partition][i][j];
                indexBits = (mode >= 10) ? 4 : 3;
                if (partitionSet & 0x80) {
                    indexBits--;
                }
                partitionSet &= 0x01;
                /* every index is read, in or out of the image, to keep
                   the bitstream in step */
                index = rdds_bcdec__bitstream_read_bits(&bstream, indexBits);
                if (i < rows && j < cols) {
                    if (index < lo[partitionSet]) lo[partitionSet] = index;
                    if (index > hi[partitionSet]) hi[partitionSet] = index;
                }
            }
        }
        for (s = 0; s <= numPartitions; ++s) {
            if (hi[s] < 0)
                continue;
            ep_i = s * 2;
            for (k = 0; k < 2; ++k) {
                int   w  = k ? hi[s] : lo[s];
                float cr = rdds_bcdec__half_to_float_quick(rdds_bcdec__finish_unquantize(
                              rdds_bcdec__interpolate(r[ep_i], r[ep_i+1], weights, w), isSigned));
                float cg = rdds_bcdec__half_to_float_quick(rdds_bcdec__finish_unquantize(
                              rdds_bcdec__interpolate(g[ep_i], g[ep_i+1], weights, w), isSigned));
                float cb = rdds_bcdec__half_to_float_quick(rdds_bcdec__finish_unquantize(
                              rdds_bcdec__interpolate(b[ep_i], b[ep_i+1], weights, w), isSigned));
                if (cr > best) best = cr;
                if (cg > best) best = cg;
                if (cb > best) best = cb;
            }
        }
        *peak = best;
        return;
    }
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            partitionSet = (mode >= 10) ? ((i|j) ? 0 : 128) : partition_sets[partition][i][j];

            indexBits = (mode >= 10) ? 4 : 3;
            /* fix-up index is specified with one less bit */
            /* The fix-up index for subset 0 is always index 0 */
            if (partitionSet & 0x80) {
                indexBits--;
            }
            partitionSet &= 0x01;

            index = rdds_bcdec__bitstream_read_bits(&bstream, indexBits);

            ep_i = partitionSet * 2;
            decompressed[j * 3 + 0] = rdds_bcdec__finish_unquantize(
                                            rdds_bcdec__interpolate(r[ep_i], r[ep_i+1], weights, index), isSigned);
            decompressed[j * 3 + 1] = rdds_bcdec__finish_unquantize(
                                            rdds_bcdec__interpolate(g[ep_i], g[ep_i+1], weights, index), isSigned);
            decompressed[j * 3 + 2] = rdds_bcdec__finish_unquantize(
                                            rdds_bcdec__interpolate(b[ep_i], b[ep_i+1], weights, index), isSigned);
        }

        decompressed += destinationPitch;
    }
}

static void rdds_bcdec_bc6h_half(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int isSigned) {
    rdds_bcdec__bc6h_block(compressedBlock, decompressedBlock, destinationPitch, isSigned, NULL, 4, 4);
}

static void rdds_bcdec_bc6h_peak(const void* compressedBlock, int isSigned,
      int cols, int rows, float* peak) {
    rdds_bcdec__bc6h_block(compressedBlock, NULL, 0, isSigned, peak, cols, rows);
}

static void rdds_bcdec_bc6h_float(const void* compressedBlock, void* decompressedBlock, int destinationPitch, int isSigned) {
    unsigned short block[16*3];
    float* decompressed;
    const unsigned short* b;
    int i, j;

    rdds_bcdec_bc6h_half(compressedBlock, block, 4*3, isSigned);
    b = block;
    decompressed = (float*)decompressedBlock;
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            decompressed[j * 3 + 0] = rdds_bcdec__half_to_float_quick(*b++);
            decompressed[j * 3 + 1] = rdds_bcdec__half_to_float_quick(*b++);
            decompressed[j * 3 + 2] = rdds_bcdec__half_to_float_quick(*b++);
        }
        decompressed += destinationPitch;
    }
}

static void rdds_bcdec__swap_values(int* a, int* b) {
    a[0] ^= b[0];
    b[0] ^= a[0];
    a[0] ^= b[0];
}

static void rdds_bcdec_bc7(const void* compressedBlock, void* decompressedBlock, int destinationPitch) {
    static char actual_bits_count[2][8] = {
        { 4, 6, 5, 7, 5, 7, 7, 5 },     /* RGBA  */
        { 0, 0, 0, 0, 6, 8, 7, 5 },     /* Alpha */
    };

    /* There are 64 possible partition sets for a two-region tile.
       Each 4x4 block represents a single shape.
       Here also every fix-up index has MSB bit set. */
    static unsigned char partition_sets[2][64][4][4] = {
        {   /* Partition table for 2-subset BPTC */
            { {128, 0,   1, 1}, {0, 0,   1, 1}, {  0, 0, 1, 1}, {0, 0, 1, 129} }, /*  0 */
            { {128, 0,   0, 1}, {0, 0,   0, 1}, {  0, 0, 0, 1}, {0, 0, 0, 129} }, /*  1 */
            { {128, 1,   1, 1}, {0, 1,   1, 1}, {  0, 1, 1, 1}, {0, 1, 1, 129} }, /*  2 */
            { {128, 0,   0, 1}, {0, 0,   1, 1}, {  0, 0, 1, 1}, {0, 1, 1, 129} }, /*  3 */
            { {128, 0,   0, 0}, {0, 0,   0, 1}, {  0, 0, 0, 1}, {0, 0, 1, 129} }, /*  4 */
            { {128, 0,   1, 1}, {0, 1,   1, 1}, {  0, 1, 1, 1}, {1, 1, 1, 129} }, /*  5 */
            { {128, 0,   0, 1}, {0, 0,   1, 1}, {  0, 1, 1, 1}, {1, 1, 1, 129} }, /*  6 */
            { {128, 0,   0, 0}, {0, 0,   0, 1}, {  0, 0, 1, 1}, {0, 1, 1, 129} }, /*  7 */
            { {128, 0,   0, 0}, {0, 0,   0, 0}, {  0, 0, 0, 1}, {0, 0, 1, 129} }, /*  8 */
            { {128, 0,   1, 1}, {0, 1,   1, 1}, {  1, 1, 1, 1}, {1, 1, 1, 129} }, /*  9 */
            { {128, 0,   0, 0}, {0, 0,   0, 1}, {  0, 1, 1, 1}, {1, 1, 1, 129} }, /* 10 */
            { {128, 0,   0, 0}, {0, 0,   0, 0}, {  0, 0, 0, 1}, {0, 1, 1, 129} }, /* 11 */
            { {128, 0,   0, 1}, {0, 1,   1, 1}, {  1, 1, 1, 1}, {1, 1, 1, 129} }, /* 12 */
            { {128, 0,   0, 0}, {0, 0,   0, 0}, {  1, 1, 1, 1}, {1, 1, 1, 129} }, /* 13 */
            { {128, 0,   0, 0}, {1, 1,   1, 1}, {  1, 1, 1, 1}, {1, 1, 1, 129} }, /* 14 */
            { {128, 0,   0, 0}, {0, 0,   0, 0}, {  0, 0, 0, 0}, {1, 1, 1, 129} }, /* 15 */
            { {128, 0,   0, 0}, {1, 0,   0, 0}, {  1, 1, 1, 0}, {1, 1, 1, 129} }, /* 16 */
            { {128, 1, 129, 1}, {0, 0,   0, 1}, {  0, 0, 0, 0}, {0, 0, 0,   0} }, /* 17 */
            { {128, 0,   0, 0}, {0, 0,   0, 0}, {129, 0, 0, 0}, {1, 1, 1,   0} }, /* 18 */
            { {128, 1, 129, 1}, {0, 0,   1, 1}, {  0, 0, 0, 1}, {0, 0, 0,   0} }, /* 19 */
            { {128, 0, 129, 1}, {0, 0,   0, 1}, {  0, 0, 0, 0}, {0, 0, 0,   0} }, /* 20 */
            { {128, 0,   0, 0}, {1, 0,   0, 0}, {129, 1, 0, 0}, {1, 1, 1,   0} }, /* 21 */
            { {128, 0,   0, 0}, {0, 0,   0, 0}, {129, 0, 0, 0}, {1, 1, 0,   0} }, /* 22 */
            { {128, 1,   1, 1}, {0, 0,   1, 1}, {  0, 0, 1, 1}, {0, 0, 0, 129} }, /* 23 */
            { {128, 0, 129, 1}, {0, 0,   0, 1}, {  0, 0, 0, 1}, {0, 0, 0,   0} }, /* 24 */
            { {128, 0,   0, 0}, {1, 0,   0, 0}, {129, 0, 0, 0}, {1, 1, 0,   0} }, /* 25 */
            { {128, 1, 129, 0}, {0, 1,   1, 0}, {  0, 1, 1, 0}, {0, 1, 1,   0} }, /* 26 */
            { {128, 0, 129, 1}, {0, 1,   1, 0}, {  0, 1, 1, 0}, {1, 1, 0,   0} }, /* 27 */
            { {128, 0,   0, 1}, {0, 1,   1, 1}, {129, 1, 1, 0}, {1, 0, 0,   0} }, /* 28 */
            { {128, 0,   0, 0}, {1, 1,   1, 1}, {129, 1, 1, 1}, {0, 0, 0,   0} }, /* 29 */
            { {128, 1, 129, 1}, {0, 0,   0, 1}, {  1, 0, 0, 0}, {1, 1, 1,   0} }, /* 30 */
            { {128, 0, 129, 1}, {1, 0,   0, 1}, {  1, 0, 0, 1}, {1, 1, 0,   0} }, /* 31 */
            { {128, 1,   0, 1}, {0, 1,   0, 1}, {  0, 1, 0, 1}, {0, 1, 0, 129} }, /* 32 */
            { {128, 0,   0, 0}, {1, 1,   1, 1}, {  0, 0, 0, 0}, {1, 1, 1, 129} }, /* 33 */
            { {128, 1,   0, 1}, {1, 0, 129, 0}, {  0, 1, 0, 1}, {1, 0, 1,   0} }, /* 34 */
            { {128, 0,   1, 1}, {0, 0,   1, 1}, {129, 1, 0, 0}, {1, 1, 0,   0} }, /* 35 */
            { {128, 0, 129, 1}, {1, 1,   0, 0}, {  0, 0, 1, 1}, {1, 1, 0,   0} }, /* 36 */
            { {128, 1,   0, 1}, {0, 1,   0, 1}, {129, 0, 1, 0}, {1, 0, 1,   0} }, /* 37 */
            { {128, 1,   1, 0}, {1, 0,   0, 1}, {  0, 1, 1, 0}, {1, 0, 0, 129} }, /* 38 */
            { {128, 1,   0, 1}, {1, 0,   1, 0}, {  1, 0, 1, 0}, {0, 1, 0, 129} }, /* 39 */
            { {128, 1, 129, 1}, {0, 0,   1, 1}, {  1, 1, 0, 0}, {1, 1, 1,   0} }, /* 40 */
            { {128, 0,   0, 1}, {0, 0,   1, 1}, {129, 1, 0, 0}, {1, 0, 0,   0} }, /* 41 */
            { {128, 0, 129, 1}, {0, 0,   1, 0}, {  0, 1, 0, 0}, {1, 1, 0,   0} }, /* 42 */
            { {128, 0, 129, 1}, {1, 0,   1, 1}, {  1, 1, 0, 1}, {1, 1, 0,   0} }, /* 43 */
            { {128, 1, 129, 0}, {1, 0,   0, 1}, {  1, 0, 0, 1}, {0, 1, 1,   0} }, /* 44 */
            { {128, 0,   1, 1}, {1, 1,   0, 0}, {  1, 1, 0, 0}, {0, 0, 1, 129} }, /* 45 */
            { {128, 1,   1, 0}, {0, 1,   1, 0}, {  1, 0, 0, 1}, {1, 0, 0, 129} }, /* 46 */
            { {128, 0,   0, 0}, {0, 1, 129, 0}, {  0, 1, 1, 0}, {0, 0, 0,   0} }, /* 47 */
            { {128, 1,   0, 0}, {1, 1, 129, 0}, {  0, 1, 0, 0}, {0, 0, 0,   0} }, /* 48 */
            { {128, 0, 129, 0}, {0, 1,   1, 1}, {  0, 0, 1, 0}, {0, 0, 0,   0} }, /* 49 */
            { {128, 0,   0, 0}, {0, 0, 129, 0}, {  0, 1, 1, 1}, {0, 0, 1,   0} }, /* 50 */
            { {128, 0,   0, 0}, {0, 1,   0, 0}, {129, 1, 1, 0}, {0, 1, 0,   0} }, /* 51 */
            { {128, 1,   1, 0}, {1, 1,   0, 0}, {  1, 0, 0, 1}, {0, 0, 1, 129} }, /* 52 */
            { {128, 0,   1, 1}, {0, 1,   1, 0}, {  1, 1, 0, 0}, {1, 0, 0, 129} }, /* 53 */
            { {128, 1, 129, 0}, {0, 0,   1, 1}, {  1, 0, 0, 1}, {1, 1, 0,   0} }, /* 54 */
            { {128, 0, 129, 1}, {1, 0,   0, 1}, {  1, 1, 0, 0}, {0, 1, 1,   0} }, /* 55 */
            { {128, 1,   1, 0}, {1, 1,   0, 0}, {  1, 1, 0, 0}, {1, 0, 0, 129} }, /* 56 */
            { {128, 1,   1, 0}, {0, 0,   1, 1}, {  0, 0, 1, 1}, {1, 0, 0, 129} }, /* 57 */
            { {128, 1,   1, 1}, {1, 1,   1, 0}, {  1, 0, 0, 0}, {0, 0, 0, 129} }, /* 58 */
            { {128, 0,   0, 1}, {1, 0,   0, 0}, {  1, 1, 1, 0}, {0, 1, 1, 129} }, /* 59 */
            { {128, 0,   0, 0}, {1, 1,   1, 1}, {  0, 0, 1, 1}, {0, 0, 1, 129} }, /* 60 */
            { {128, 0, 129, 1}, {0, 0,   1, 1}, {  1, 1, 1, 1}, {0, 0, 0,   0} }, /* 61 */
            { {128, 0, 129, 0}, {0, 0,   1, 0}, {  1, 1, 1, 0}, {1, 1, 1,   0} }, /* 62 */
            { {128, 1,   0, 0}, {0, 1,   0, 0}, {  0, 1, 1, 1}, {0, 1, 1, 129} }  /* 63 */
        },
        {   /* Partition table for 3-subset BPTC */
            { {128, 0, 1, 129}, {0,   0,   1, 1}, {  0,   2,   2, 1}, {  2,   2, 2, 130} }, /*  0 */
            { {128, 0, 0, 129}, {0,   0,   1, 1}, {130,   2,   1, 1}, {  2,   2, 2,   1} }, /*  1 */
            { {128, 0, 0,   0}, {2,   0,   0, 1}, {130,   2,   1, 1}, {  2,   2, 1, 129} }, /*  2 */
            { {128, 2, 2, 130}, {0,   0,   2, 2}, {  0,   0,   1, 1}, {  0,   1, 1, 129} }, /*  3 */
            { {128, 0, 0,   0}, {0,   0,   0, 0}, {129,   1,   2, 2}, {  1,   1, 2, 130} }, /*  4 */
            { {128, 0, 1, 129}, {0,   0,   1, 1}, {  0,   0,   2, 2}, {  0,   0, 2, 130} }, /*  5 */
            { {128, 0, 2, 130}, {0,   0,   2, 2}, {  1,   1,   1, 1}, {  1,   1, 1, 129} }, /*  6 */
            { {128, 0, 1,   1}, {0,   0,   1, 1}, {130,   2,   1, 1}, {  2,   2, 1, 129} }, /*  7 */
            { {128, 0, 0,   0}, {0,   0,   0, 0}, {129,   1,   1, 1}, {  2,   2, 2, 130} }, /*  8 */
            { {128, 0, 0,   0}, {1,   1,   1, 1}, {129,   1,   1, 1}, {  2,   2, 2, 130} }, /*  9 */
            { {128, 0, 0,   0}, {1,   1, 129, 1}, {  2,   2,   2, 2}, {  2,   2, 2, 130} }, /* 10 */
            { {128, 0, 1,   2}, {0,   0, 129, 2}, {  0,   0,   1, 2}, {  0,   0, 1, 130} }, /* 11 */
            { {128, 1, 1,   2}, {0,   1, 129, 2}, {  0,   1,   1, 2}, {  0,   1, 1, 130} }, /* 12 */
            { {128, 1, 2,   2}, {0, 129,   2, 2}, {  0,   1,   2, 2}, {  0,   1, 2, 130} }, /* 13 */
            { {128, 0, 1, 129}, {0,   1,   1, 2}, {  1,   1,   2, 2}, {  1,   2, 2, 130} }, /* 14 */
            { {128, 0, 1, 129}, {2,   0,   0, 1}, {130,   2,   0, 0}, {  2,   2, 2,   0} }, /* 15 */
            { {128, 0, 0, 129}, {0,   0,   1, 1}, {  0,   1,   1, 2}, {  1,   1, 2, 130} }, /* 16 */
            { {128, 1, 1, 129}, {0,   0,   1, 1}, {130,   0,   0, 1}, {  2,   2, 0,   0} }, /* 17 */
            { {128, 0, 0,   0}, {1,   1,   2, 2}, {129,   1,   2, 2}, {  1,   1, 2, 130} }, /* 18 */
            { {128, 0, 2, 130}, {0,   0,   2, 2}, {  0,   0,   2, 2}, {  1,   1, 1, 129} }, /* 19 */
            { {128, 1, 1, 129}, {0,   1,   1, 1}, {  0,   2,   2, 2}, {  0,   2, 2, 130} }, /* 20 */
            { {128, 0, 0, 129}, {0,   0,   0, 1}, {130,   2,   2, 1}, {  2,   2, 2,   1} }, /* 21 */
            { {128, 0, 0,   0}, {0,   0, 129, 1}, {  0,   1,   2, 2}, {  0,   1, 2, 130} }, /* 22 */
            { {128, 0, 0,   0}, {1,   1,   0, 0}, {130,   2, 129, 0}, {  2,   2, 1,   0} }, /* 23 */
            { {128, 1, 2, 130}, {0, 129,   2, 2}, {  0,   0,   1, 1}, {  0,   0, 0,   0} }, /* 24 */
            { {128, 0, 1,   2}, {0,   0,   1, 2}, {129,   1,   2, 2}, {  2,   2, 2, 130} }, /* 25 */
            { {128, 1, 1,   0}, {1,   2, 130, 1}, {129,   2,   2, 1}, {  0,   1, 1,   0} }, /* 26 */
            { {128, 0, 0,   0}, {0,   1, 129, 0}, {  1,   2, 130, 1}, {  1,   2, 2,   1} }, /* 27 */
            { {128, 0, 2,   2}, {1,   1,   0, 2}, {129,   1,   0, 2}, {  0,   0, 2, 130} }, /* 28 */
            { {128, 1, 1,   0}, {0, 129,   1, 0}, {  2,   0,   0, 2}, {  2,   2, 2, 130} }, /* 29 */
            { {128, 0, 1,   1}, {0,   1,   2, 2}, {  0,   1, 130, 2}, {  0,   0, 1, 129} }, /* 30 */
            { {128, 0, 0,   0}, {2,   0,   0, 0}, {130,   2,   1, 1}, {  2,   2, 2, 129} }, /* 31 */
            { {128, 0, 0,   0}, {0,   0,   0, 2}, {129,   1,   2, 2}, {  1,   2, 2, 130} }, /* 32 */
            { {128, 2, 2, 130}, {0,   0,   2, 2}, {  0,   0,   1, 2}, {  0,   0, 1, 129} }, /* 33 */
            { {128, 0, 1, 129}, {0,   0,   1, 2}, {  0,   0,   2, 2}, {  0,   2, 2, 130} }, /* 34 */
            { {128, 1, 2,   0}, {0, 129,   2, 0}, {  0,   1, 130, 0}, {  0,   1, 2,   0} }, /* 35 */
            { {128, 0, 0,   0}, {1,   1, 129, 1}, {  2,   2, 130, 2}, {  0,   0, 0,   0} }, /* 36 */
            { {128, 1, 2,   0}, {1,   2,   0, 1}, {130,   0, 129, 2}, {  0,   1, 2,   0} }, /* 37 */
            { {128, 1, 2,   0}, {2,   0,   1, 2}, {129, 130,   0, 1}, {  0,   1, 2,   0} }, /* 38 */
            { {128, 0, 1,   1}, {2,   2,   0, 0}, {  1,   1, 130, 2}, {  0,   0, 1, 129} }, /* 39 */
            { {128, 0, 1,   1}, {1,   1, 130, 2}, {  2,   2,   0, 0}, {  0,   0, 1, 129} }, /* 40 */
            { {128, 1, 0, 129}, {0,   1,   0, 1}, {  2,   2,   2, 2}, {  2,   2, 2, 130} }, /* 41 */
            { {128, 0, 0,   0}, {0,   0,   0, 0}, {130,   1,   2, 1}, {  2,   1, 2, 129} }, /* 42 */
            { {128, 0, 2,   2}, {1, 129,   2, 2}, {  0,   0,   2, 2}, {  1,   1, 2, 130} }, /* 43 */
            { {128, 0, 2, 130}, {0,   0,   1, 1}, {  0,   0,   2, 2}, {  0,   0, 1, 129} }, /* 44 */
            { {128, 2, 2,   0}, {1,   2, 130, 1}, {  0,   2,   2, 0}, {  1,   2, 2, 129} }, /* 45 */
            { {128, 1, 0,   1}, {2,   2, 130, 2}, {  2,   2,   2, 2}, {  0,   1, 0, 129} }, /* 46 */
            { {128, 0, 0,   0}, {2,   1,   2, 1}, {130,   1,   2, 1}, {  2,   1, 2, 129} }, /* 47 */
            { {128, 1, 0, 129}, {0,   1,   0, 1}, {  0,   1,   0, 1}, {  2,   2, 2, 130} }, /* 48 */
            { {128, 2, 2, 130}, {0,   1,   1, 1}, {  0,   2,   2, 2}, {  0,   1, 1, 129} }, /* 49 */
            { {128, 0, 0,   2}, {1, 129,   1, 2}, {  0,   0,   0, 2}, {  1,   1, 1, 130} }, /* 50 */
            { {128, 0, 0,   0}, {2, 129,   1, 2}, {  2,   1,   1, 2}, {  2,   1, 1, 130} }, /* 51 */
            { {128, 2, 2,   2}, {0, 129,   1, 1}, {  0,   1,   1, 1}, {  0,   2, 2, 130} }, /* 52 */
            { {128, 0, 0,   2}, {1,   1,   1, 2}, {129,   1,   1, 2}, {  0,   0, 0, 130} }, /* 53 */
            { {128, 1, 1,   0}, {0, 129,   1, 0}, {  0,   1,   1, 0}, {  2,   2, 2, 130} }, /* 54 */
            { {128, 0, 0,   0}, {0,   0,   0, 0}, {  2,   1, 129, 2}, {  2,   1, 1, 130} }, /* 55 */
            { {128, 1, 1,   0}, {0, 129,   1, 0}, {  2,   2,   2, 2}, {  2,   2, 2, 130} }, /* 56 */
            { {128, 0, 2,   2}, {0,   0,   1, 1}, {  0,   0, 129, 1}, {  0,   0, 2, 130} }, /* 57 */
            { {128, 0, 2,   2}, {1,   1,   2, 2}, {129,   1,   2, 2}, {  0,   0, 2, 130} }, /* 58 */
            { {128, 0, 0,   0}, {0,   0,   0, 0}, {  0,   0,   0, 0}, {  2, 129, 1, 130} }, /* 59 */
            { {128, 0, 0, 130}, {0,   0,   0, 1}, {  0,   0,   0, 2}, {  0,   0, 0, 129} }, /* 60 */
            { {128, 2, 2,   2}, {1,   2,   2, 2}, {  0,   2,   2, 2}, {129,   2, 2, 130} }, /* 61 */
            { {128, 1, 0, 129}, {2,   2,   2, 2}, {  2,   2,   2, 2}, {  2,   2, 2, 130} }, /* 62 */
            { {128, 1, 1, 129}, {2,   0,   1, 1}, {130,   2,   0, 1}, {  2,   2, 2,   0} }  /* 63 */
        }
    };

    static int aWeight2[] = { 0, 21, 43, 64 };
    static int aWeight3[] = { 0, 9, 18, 27, 37, 46, 55, 64 };
    static int aWeight4[] = { 0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64 };

    static unsigned char sModeHasPBits = 0xCB;

    rdds_bcdec__bitstream_t bstream;
    int mode, partition, numPartitions, numEndpoints, i, j, k, rotation, partitionSet;
    int indexSelectionBit, indexBits, indexBits2, index, index2;
    /* Zero-initialized: modes 0-3 carry no explicit alpha bits, so
     * endpoints[][3] is never written by the extraction step above, yet
     * the P-bit modes (0, 1, 3) still left-shift all four components
     * below.  Reading the indeterminate value was undefined behaviour
     * and could shift a large signed value out of range (caught by
     * UBSan).  The alpha slot is overwritten with 0xFF for those modes,
     * so decoded output is unchanged. */
    int endpoints[6][4] = {{0}};
    char indices[4][4];
    int r, g, b, a;
    int* weights, * weights2;
    unsigned char* decompressed;

    decompressed = (unsigned char*)decompressedBlock;

    bstream.low  = RDDS_RL64((const unsigned char*)compressedBlock);
    bstream.high = RDDS_RL64((const unsigned char*)compressedBlock + 8);

    for (mode = 0; mode < 8 && (0 == rdds_bcdec__bitstream_read_bit(&bstream)); ++mode);

    /* unexpected mode, clear the block (transparent black) */
    if (mode >= 8) {
        for (i = 0; i < 4; ++i) {
            for (j = 0; j < 4; ++j) {
                decompressed[j * 4 + 0] = 0;
                decompressed[j * 4 + 1] = 0;
                decompressed[j * 4 + 2] = 0;
                decompressed[j * 4 + 3] = 0;
            }
            decompressed += destinationPitch;
        }

        return;
    }

    partition = 0;
    numPartitions = 1;
    rotation = 0;
    indexSelectionBit = 0;

    if (mode == 0 || mode == 1 || mode == 2 || mode == 3 || mode == 7) {
        numPartitions = (mode == 0 || mode == 2) ? 3 : 2;
        partition = rdds_bcdec__bitstream_read_bits(&bstream, (mode == 0) ? 4 : 6);
    }

    numEndpoints = numPartitions * 2;

    if (mode == 4 || mode == 5) {
        rotation = rdds_bcdec__bitstream_read_bits(&bstream, 2);

        if (mode == 4) {
            indexSelectionBit = rdds_bcdec__bitstream_read_bit(&bstream);
        }
    }

    /* Extract endpoints */
    /* RGB */
    for (i = 0; i < 3; ++i) {
        for (j = 0; j < numEndpoints; ++j) {
            endpoints[j][i] = rdds_bcdec__bitstream_read_bits(&bstream, actual_bits_count[0][mode]);
        }
    }
    /* Alpha (if any) */
    if (actual_bits_count[1][mode] > 0) {
        for (j = 0; j < numEndpoints; ++j) {
            endpoints[j][3] = rdds_bcdec__bitstream_read_bits(&bstream, actual_bits_count[1][mode]);
        }
    }

    /* Fully decode endpoints */
    /* First handle modes that have P-bits */
    if (mode == 0 || mode == 1 || mode == 3 || mode == 6 || mode == 7) {
        for (i = 0; i < numEndpoints; ++i) {
            /* component-wise left-shift */
            for (j = 0; j < 4; ++j) {
                endpoints[i][j] <<= 1;
            }
        }

        /* if P-bit is shared */
        if (mode == 1) {
            i = rdds_bcdec__bitstream_read_bit(&bstream);
            j = rdds_bcdec__bitstream_read_bit(&bstream);

            /* rgb component-wise insert pbits */
            for (k = 0; k < 3; ++k) {
                endpoints[0][k] |= i;
                endpoints[1][k] |= i;
                endpoints[2][k] |= j;
                endpoints[3][k] |= j;
            }
        } else if (sModeHasPBits & (1 << mode)) {
            /* unique P-bit per endpoint */
            for (i = 0; i < numEndpoints; ++i) {
                j = rdds_bcdec__bitstream_read_bit(&bstream);
                for (k = 0; k < 4; ++k) {
                    endpoints[i][k] |= j;
                }
            }
        }
    }

    for (i = 0; i < numEndpoints; ++i) {
        /* get color components precision including pbit */
        j = actual_bits_count[0][mode] + ((sModeHasPBits >> mode) & 1);

        for (k = 0; k < 3; ++k) {
            /* left shift endpoint components so that their MSB lies in bit 7 */
            endpoints[i][k] = endpoints[i][k] << (8 - j);
            /* Replicate each component's MSB into the LSBs revealed by the left-shift operation above */
            endpoints[i][k] = endpoints[i][k] | (endpoints[i][k] >> j);
        }

        /* get alpha component precision including pbit */
        j = actual_bits_count[1][mode] + ((sModeHasPBits >> mode) & 1);

        /* left shift endpoint components so that their MSB lies in bit 7 */
        endpoints[i][3] = endpoints[i][3] << (8 - j);
        /* Replicate each component's MSB into the LSBs revealed by the left-shift operation above */
        endpoints[i][3] = endpoints[i][3] | (endpoints[i][3] >> j);
    }

    /* If this mode does not explicitly define the alpha component */
    /* set alpha equal to 1.0 */
    if (!actual_bits_count[1][mode]) {
        for (j = 0; j < numEndpoints; ++j) {
            endpoints[j][3] = 0xFF;
        }
    }

    /* Determine weights tables */
    indexBits = (mode == 0 || mode == 1) ? 3 : ((mode == 6) ? 4 : 2);
    indexBits2 = (mode == 4) ? 3 : ((mode == 5) ? 2 : 0);
    weights = (indexBits == 2) ? aWeight2 : ((indexBits == 3) ? aWeight3 : aWeight4);
    weights2 = (indexBits2 == 2) ? aWeight2 : aWeight3;

    /* Quite inconvenient that indices aren't interleaved so we have to make 2 passes here */
    /* Pass #1: collecting color indices */
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            partitionSet = (numPartitions == 1) ? ((i | j) ? 0 : 128) : partition_sets[numPartitions - 2][partition][i][j];

            indexBits = (mode == 0 || mode == 1) ? 3 : ((mode == 6) ? 4 : 2);
            /* fix-up index is specified with one less bit */
            /* The fix-up index for subset 0 is always index 0 */
            if (partitionSet & 0x80) {
                indexBits--;
            }

            indices[i][j] = rdds_bcdec__bitstream_read_bits(&bstream, indexBits);
        }
    }

    /* Pass #2: reading alpha indices (if any) and interpolating & rotating */
    for (i = 0; i < 4; ++i) {
        for (j = 0; j < 4; ++j) {
            partitionSet = (numPartitions == 1) ? ((i|j) ? 0 : 128) : partition_sets[numPartitions - 2][partition][i][j];
            partitionSet &= 0x03;

            index = indices[i][j];

            if (!indexBits2) {
                r = rdds_bcdec__interpolate(endpoints[partitionSet * 2][0], endpoints[partitionSet * 2 + 1][0], weights, index);
                g = rdds_bcdec__interpolate(endpoints[partitionSet * 2][1], endpoints[partitionSet * 2 + 1][1], weights, index);
                b = rdds_bcdec__interpolate(endpoints[partitionSet * 2][2], endpoints[partitionSet * 2 + 1][2], weights, index);
                a = rdds_bcdec__interpolate(endpoints[partitionSet * 2][3], endpoints[partitionSet * 2 + 1][3], weights, index);
            } else {
                index2 = rdds_bcdec__bitstream_read_bits(&bstream, (i|j) ? indexBits2 : (indexBits2 - 1));
                /* The index value for interpolating color comes from the secondary index bits for the texel
                   if the mode has an index selection bit and its value is one, and from the primary index bits otherwise.
                   The alpha index comes from the secondary index bits if the block has a secondary index and
                   the block either doesn’t have an index selection bit or that bit is zero, and from the primary index bits otherwise. */
                if (!indexSelectionBit) {
                    r = rdds_bcdec__interpolate(endpoints[partitionSet * 2][0], endpoints[partitionSet * 2 + 1][0],  weights,  index);
                    g = rdds_bcdec__interpolate(endpoints[partitionSet * 2][1], endpoints[partitionSet * 2 + 1][1],  weights,  index);
                    b = rdds_bcdec__interpolate(endpoints[partitionSet * 2][2], endpoints[partitionSet * 2 + 1][2],  weights,  index);
                    a = rdds_bcdec__interpolate(endpoints[partitionSet * 2][3], endpoints[partitionSet * 2 + 1][3], weights2, index2);
                } else {
                    r = rdds_bcdec__interpolate(endpoints[partitionSet * 2][0], endpoints[partitionSet * 2 + 1][0], weights2, index2);
                    g = rdds_bcdec__interpolate(endpoints[partitionSet * 2][1], endpoints[partitionSet * 2 + 1][1], weights2, index2);
                    b = rdds_bcdec__interpolate(endpoints[partitionSet * 2][2], endpoints[partitionSet * 2 + 1][2], weights2, index2);
                    a = rdds_bcdec__interpolate(endpoints[partitionSet * 2][3], endpoints[partitionSet * 2 + 1][3],  weights,  index);
                }
            }

            switch (rotation) {
                case 1: {   /* 01 – Block format is Scalar(R) Vector(AGB) - swap A and R */
                    rdds_bcdec__swap_values(&a, &r);
                } break;
                case 2: {   /* 10 – Block format is Scalar(G) Vector(RAB) - swap A and G */
                    rdds_bcdec__swap_values(&a, &g);
                } break;
                case 3: {   /* 11 - Block format is Scalar(B) Vector(RGA) - swap A and B */
                    rdds_bcdec__swap_values(&a, &b);
                } break;
            }

            decompressed[j * 4 + 0] = r;
            decompressed[j * 4 + 1] = g;
            decompressed[j * 4 + 2] = b;
            decompressed[j * 4 + 3] = a;
        }

        decompressed += destinationPitch;
    }
}


/* ================================================================== *
 *  DDS container parsing + format dispatch + public rdds_t API       *
 * ================================================================== */


/* DDS magic and DDS_PIXELFORMAT flags */
#define RDDS_MAGIC          0x20534444u /* "DDS " little-endian */
#define RDDS_DDSD_PITCH     0x00000008u
#define RDDS_DDPF_ALPHAPIXELS 0x00000001u
#define RDDS_DDPF_ALPHA     0x00000002u
#define RDDS_DDPF_FOURCC    0x00000004u
#define RDDS_DDPF_RGB       0x00000040u
#define RDDS_DDPF_LUMINANCE 0x00020000u
#define RDDS_DDPF_BUMPDUDV  0x00080000u
#define RDDS_DDPF_BUMPLUMINANCE 0x00040000u

#define RDDS_FOURCC(a,b,c,d) \
   (  (uint32_t)(uint8_t)(a)        | ((uint32_t)(uint8_t)(b) << 8) \
   | ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

enum rdds_fmt
{
   RDDS_FMT_UNKNOWN = 0,
   RDDS_FMT_BC1,        /* DXT1                          */
   RDDS_FMT_BC2,        /* DXT3                          */
   RDDS_FMT_BC2_PM,     /* DXT2 (premultiplied alpha)    */
   RDDS_FMT_BC3,        /* DXT5                          */
   RDDS_FMT_BC3_PM,     /* DXT4 (premultiplied alpha)    */
   RDDS_FMT_BC4,        /* ATI1 / BC4U (single channel)  */
   RDDS_FMT_BC5,        /* ATI2 / BC5U (two channel)     */
   RDDS_FMT_BC4S,       /* BC4S / BC4_SNORM (signed)     */
   RDDS_FMT_BC5S,       /* BC5S / BC5_SNORM (signed)     */
   RDDS_FMT_BC6H_UF16,  /* DX10 unsigned HDR             */
   RDDS_FMT_BC6H_SF16,  /* DX10 signed HDR               */
   RDDS_FMT_BC7,        /* DX10 LDR RGBA                 */
   RDDS_FMT_RGBA        /* uncompressed                  */
};

/* Channel decomposition for the uncompressed path, derived from the
 * header masks once at begin.  Recomputing it per sliced call measured
 * ~20% slower overall on a 2048x2048 32bpp surface - the setup is
 * cheap, but hoisting it keeps the row loop free of the default-mask
 * fixup branches. */
typedef struct
{
   unsigned bpp;             /* whole bytes per texel, 0 for R1        */
   unsigned rs, gs, bs, as;  /* channel shift                           */
   unsigned rb, gb, bb, ab;  /* channel bit width                       */
   unsigned rmax, gmax, bmax, amax; /* (1<<bits)-1, precomputed         */
   int      lum;             /* replicate R -> G,B (DDPF_LUMINANCE)     */
   int      premul;
   int      snorm;         /* 1: signed R/RG; 2: signed RG, unsigned B;
                            * 3: signed RGB, unsigned A; 4: signed RGBA */
   int      xrbias;
   /* Fast byte-shuffle path for 8-bit byte-aligned channels: sh_[rgba]
    * name the source byte index inside a little-endian texel that feeds
    * each output channel (0xFF = "fill with 255", used for absent alpha).
    * shuffle is 1 only when every present channel qualifies.  */
   int      shuffle;
   unsigned char sh_r, sh_g, sh_b, sh_a;
} rdds_rgba_masks_t;

typedef struct
{
   enum rdds_fmt fmt;
   unsigned width;
   unsigned height;
   size_t   data_offset;   /* byte offset of mip 0 pixel data */
   size_t   row_pitch;     /* uncompressed bytes between row starts */
   unsigned rgb_bits;      /* uncompressed only            */
   int      luminance;     /* DDPF_LUMINANCE set           */
   int      rgb_pair;      /* 1: RGBG, 2: GRGB byte order  */
   int      yuv_alpha;     /* DXGI 100/101/102 packed 4:4:4 */
   int      yuv_planar;    /* DXGI 103/104/105 semiplanar 4:2:0 */
   int      yuv_pair;      /* 1: YUY2, 2: UYVY, 3: Y210, 4: Y216 */
   int      opaque;
   int      float_bits;    /* 0, otherwise floating-point word width */
   int      packed_float;  /* DXGI 26 (11/11/10) or 67 (RGB9E5) */
   int      premul;
   int      snorm;         /* 1: signed R/RG; 2: signed RG, unsigned B;
                            * 3: signed RGB, unsigned A; 4: signed RGBA */
   int      xrbias;
   uint32_t rmask, gmask, bmask, amask; /* uncompressed only */
} rdds_info_t;

#define RDDS_PHASE_IDLE 0
#define RDDS_PHASE_SCAN 1   /* float pass 1: peak channel search */
#define RDDS_PHASE_ROWS 2   /* pack rows into the output surface */

/* Output texels produced per sliced call.  Sized from the slowest
 * format so one call stays well inside a frame: BC6H measures about
 * 63 Mtexel/s per pass on a modern desktop core, so 16K texels is
 * roughly 0.26 ms there, and proportionally less for the cheaper
 * formats.  Slicing granularity is one block row (four texel rows) for
 * the block formats and one pixel row for uncompressed, so a surface
 * wide enough that a single row exceeds the budget rounds up to one
 * row per call rather than subdividing further. */
#define RDDS_TEXELS_PER_CALL 16384u

struct rdds
{
   uint8_t    *buff_data;
   uint32_t   *output_image;
   rdds_info_t info;       /* latched at begin */
   size_t      len;        /* buffer length latched at begin */
   unsigned    cursor;     /* next block row, or pixel row when RGBA */
   unsigned    rows_total; /* blocks_y, or height when RGBA */
   unsigned    rows_step;  /* rows per call, from the budget above */
   rdds_rgba_masks_t m;    /* uncompressed only, derived at begin */
   float       maxc;       /* floating-point peak accumulator */
   float       inv_white2;
   int         hdr;
   int         phase;
   int         swap_rb;    /* supports_rgba latched at begin */
   uint32_t   *lut;        /* 8/16bpp: packed-value -> packed RGBA, or NULL */
};


static INLINE uint32_t rdds_rd32(const uint8_t *p)
{
   return   (uint32_t)p[0]        | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* DXGI_FORMAT subset we care about (DX10 extended header) */
static enum rdds_fmt rdds_from_dxgi(uint32_t dxgi)
{
   switch (dxgi)
   {
      case 70: /* BC1_TYPELESS   */
      case 71: /* BC1_UNORM      */
      case 72: /* BC1_UNORM_SRGB */
         return RDDS_FMT_BC1;
      case 73: /* BC2_TYPELESS   */
      case 74: /* BC2_UNORM      */
      case 75: /* BC2_UNORM_SRGB */
         return RDDS_FMT_BC2;
      case 76: /* BC3_TYPELESS   */
      case 77: /* BC3_UNORM      */
      case 78: /* BC3_UNORM_SRGB */
         return RDDS_FMT_BC3;
      case 79: /* BC4_TYPELESS   */
      case 80: /* BC4_UNORM      */
         return RDDS_FMT_BC4;
      case 81: /* BC4_SNORM      */
         return RDDS_FMT_BC4S;
      case 82: /* BC5_TYPELESS   */
      case 83: /* BC5_UNORM      */
         return RDDS_FMT_BC5;
      case 84: /* BC5_SNORM      */
         return RDDS_FMT_BC5S;
      case 94: /* BC6H_TYPELESS  */
      case 95: /* BC6H_UF16      */
         return RDDS_FMT_BC6H_UF16;
      case 96: /* BC6H_SF16      */
         return RDDS_FMT_BC6H_SF16;
      case 97: /* BC7_TYPELESS   */
      case 98: /* BC7_UNORM      */
      case 99: /* BC7_UNORM_SRGB */
         return RDDS_FMT_BC7;
      default:
         break;
   }
   return RDDS_FMT_UNKNOWN;
}

static bool rdds_dxgi_masks(uint32_t dxgi, rdds_info_t *out)
{
   out->rgb_bits = 32;
   switch (dxgi)
   {
      case 31: /* R8G8B8A8_SNORM */
         out->rmask = 0xFF; out->gmask = 0xFF00;
         out->bmask = 0xFF0000; out->amask = 0xFF000000u;
         out->snorm = 4;
         break;
      case 13: /* R16G16B16A16_SNORM */
         out->rgb_bits = 64;
         out->snorm = 4;
         break;
      case 26: /* R11G11B10_FLOAT */
      case 67: /* R9G9B9E5_SHAREDEXP */
         out->float_bits = 32;
         out->packed_float = (int)dxgi;
         break;
      case 41: /* R32_FLOAT */
      case 16: /* R32G32_FLOAT */
      case 6:  /* R32G32B32_FLOAT */
      case 2:  /* R32G32B32A32_FLOAT */
         out->rgb_bits = dxgi == 41 ? 32 : (dxgi == 16 ? 64
               : (dxgi == 6 ? 96 : 128));
         out->float_bits = 32;
         break;
      case 10: /* R16G16B16A16_FLOAT */
      case 54: /* R16_FLOAT */
      case 34: /* R16G16_FLOAT */
         out->rgb_bits = dxgi == 10 ? 64 : (dxgi == 54 ? 16 : 32);
         out->float_bits = 16;
         break;
      case 11: /* R16G16B16A16_UNORM */
         out->rgb_bits = 64;
         break;
      case 66: /* R1_UNORM */
         out->rgb_bits = 1;
         out->rmask = 1;
         break;
      case 100: /* AYUV */
      case 101: /* Y410 */
      case 102: /* Y416 */
         out->yuv_alpha = (int)dxgi;
         out->rgb_bits = dxgi == 102 ? 64 : 32;
         out->amask = dxgi == 102 ? 0 : (dxgi == 101 ? 0xC0000000u : 0xFF000000u);
         break;
      case 103: /* NV12 */
      case 104: /* P010 */
      case 105: /* P016 */
         out->yuv_planar = (int)dxgi;
         out->rgb_bits = dxgi == 103 ? 8 : 16;
         break;
      case 108: /* Y210 */
      case 109: /* Y216 */
         out->yuv_pair = dxgi == 108 ? 3 : 4;
         break;
      case 107: /* YUY2 */
         out->rgb_bits = 16;
         out->yuv_pair = 1;
         break;
      case 68: /* R8G8_B8G8_UNORM */
      case 69: /* G8R8_G8B8_UNORM */
         out->rgb_bits = 16;
         out->rgb_pair = (dxgi == 68) ? 1 : 2;
         break;
      case 58: /* R16_SNORM */
         out->rgb_bits = 16;
         out->rmask = 0xFFFF; out->snorm = 1;
         break;
      case 37: /* R16G16_SNORM */
         out->rmask = 0xFFFF; out->gmask = 0xFFFF0000u; out->snorm = 1;
         break;
      case 63: /* R8_SNORM */
         out->rgb_bits = 8;
         out->rmask = 0xFF; out->snorm = 1;
         break;
      case 51: /* R8G8_SNORM */
         out->rgb_bits = 16;
         out->rmask = 0xFF; out->gmask = 0xFF00; out->snorm = 1;
         break;
      case 61: /* R8_UNORM */
         out->rgb_bits = 8;
         out->rmask = 0xFF;
         break;
      case 49: /* R8G8_UNORM */
         out->rgb_bits = 16;
         out->rmask = 0xFF; out->gmask = 0xFF00;
         break;
      case 56: /* R16_UNORM */
         out->rgb_bits = 16;
         out->rmask = 0xFFFF;
         break;
      case 35: /* R16G16_UNORM */
         out->rmask = 0xFFFF; out->gmask = 0xFFFF0000u;
         break;
      case 65: /* A8_UNORM */
         out->rgb_bits = 8;
         out->amask = 0xFF;
         break;
      case 28: /* R8G8B8A8_UNORM */
      case 29: /* R8G8B8A8_UNORM_SRGB */
         out->rmask = 0xFF; out->gmask = 0xFF00;
         out->bmask = 0xFF0000; out->amask = 0xFF000000u;
         break;
      case 87: /* B8G8R8A8_UNORM */
      case 91: /* B8G8R8A8_UNORM_SRGB */
      case 88: /* B8G8R8X8_UNORM */
      case 93: /* B8G8R8X8_UNORM_SRGB */
         out->rmask = 0xFF0000; out->gmask = 0xFF00;
         out->bmask = 0xFF;
         out->amask = (dxgi == 88 || dxgi == 93) ? 0 : 0xFF000000u;
         break;
      case 89: /* R10G10B10_XR_BIAS_A2_UNORM */
         out->xrbias = 1;
         /* fallthrough */
      case 24: /* R10G10B10A2_UNORM */
         out->rmask = 0x3FF; out->gmask = 0xFFC00;
         out->bmask = 0x3FF00000; out->amask = 0xC0000000u;
         break;
      case 85: /* B5G6R5_UNORM */
         out->rgb_bits = 16;
         out->rmask = 0xF800; out->gmask = 0x7E0;
         out->bmask = 0x1F;
         break;
      case 86: /* B5G5R5A1_UNORM */
         out->rgb_bits = 16;
         out->rmask = 0x7C00; out->gmask = 0x3E0;
         out->bmask = 0x1F; out->amask = 0x8000;
         break;
      case 191: /* A4B4G4R4_UNORM: alpha occupies the low nibble. */
         out->rgb_bits = 16;
         out->rmask = 0xF000; out->gmask = 0xF00;
         out->bmask = 0xF0; out->amask = 0xF;
         break;
      case 115: /* B4G4R4A4_UNORM */
         out->rgb_bits = 16;
         out->rmask = 0xF00; out->gmask = 0xF0;
         out->bmask = 0xF; out->amask = 0xF000;
         break;
      default:
         return false;
   }
   out->fmt = RDDS_FMT_RGBA;
   return true;
}

static size_t rdds_row_bytes(const rdds_info_t *info)
{
   if (info->rgb_bits == 1)
      return ((size_t)info->width + 7u) >> 3;
   return (size_t)info->width * (info->rgb_bits >> 3);
}

/* Parse the 128-byte (or 148-byte with DX10) header. */
static bool rdds_parse_header(const uint8_t *data, size_t len,
      rdds_info_t *out)
{
   uint32_t pf_flags, fourcc;
   size_t   off = 128; /* 4 magic + 124 header */

   if (len < 128)
      return false;
   if (rdds_rd32(data) != RDDS_MAGIC)
      return false;
   if (rdds_rd32(data + 4) != 124) /* dwSize of DDS_HEADER */
      return false;

   out->fmt         = RDDS_FMT_UNKNOWN;
   out->height      = rdds_rd32(data + 12);
   out->width       = rdds_rd32(data + 16);
   out->rgb_bits    = 0;
   out->row_pitch   = 0;
   out->luminance   = 0;
   out->rgb_pair    = 0;
   out->yuv_pair    = 0;
   out->yuv_alpha   = 0;
   out->yuv_planar  = 0;
   out->opaque      = 0;
   out->float_bits  = 0;
   out->packed_float = 0;
   out->premul      = 0;
   out->snorm       = 0;
   out->xrbias      = 0;
   out->rmask = out->gmask = out->bmask = out->amask = 0;

   pf_flags         = rdds_rd32(data + 80);
   fourcc           = rdds_rd32(data + 84);

   if (out->width == 0 || out->height == 0)
      return false;
   /* Guard the malloc size (width*height*4) against overflow.
    *
    * DDS dimensions are 32-bit header fields, so their product times
    * four can overflow even a 64-bit size_t and has to be checked
    * rather than merely widened.  Check the product by dividing,
    * though, rather than capping each side: a per-side ceiling of
    * 0x7fff refuses a 32768x8192 surface that decodes to only 1 GiB,
    * while admitting 32767x32767 at 4 GiB - it bounds the wrong
    * quantity.  Rejecting only what cannot be addressed on this host
    * lets the allocation decide, and a request malloc cannot satisfy
    * fails there, which the caller already handles.  On a 32-bit host
    * this is the same wrap guard the old constant approximated, now
    * exact. */
   {
      size_t max_px = (size_t)-1 / sizeof(uint32_t);
      if ((size_t)out->width > max_px / (size_t)out->height)
         return false;
      /* Row addressing inside the decoders is 'py * width + px' in
       * unsigned int, so the texel count has to fit there too or the
       * index wraps and the surface decodes scrambled (in bounds, but
       * wrong).  Widening that multiply to size_t at every texel
       * measured ~9% slower on BC3, and nothing legitimate is affected:
       * 2^32 texels is a 16 GiB decoded mip.  Refuse it here instead
       * and keep the inner loops narrow.  On a 32-bit host the guard
       * above is the binding one and this never fires. */
      if ((size_t)out->width * (size_t)out->height > (size_t)UINT_MAX)
         return false;
   }

   if (pf_flags & RDDS_DDPF_FOURCC)
   {
      if      (fourcc == RDDS_FOURCC('D','X','T','1'))
         out->fmt = RDDS_FMT_BC1;
      else if (fourcc == RDDS_FOURCC('D','X','T','2'))
         out->fmt = RDDS_FMT_BC2_PM;
      else if (fourcc == RDDS_FOURCC('D','X','T','3'))
         out->fmt = RDDS_FMT_BC2;
      else if (fourcc == RDDS_FOURCC('D','X','T','4'))
         out->fmt = RDDS_FMT_BC3_PM;
      else if (fourcc == RDDS_FOURCC('D','X','T','5'))
         out->fmt = RDDS_FMT_BC3;
      else if (   fourcc == RDDS_FOURCC('A','T','I','1')
               || fourcc == RDDS_FOURCC('B','C','4','U'))
         out->fmt = RDDS_FMT_BC4;
      else if (fourcc == RDDS_FOURCC('B','C','4','S'))
         out->fmt = RDDS_FMT_BC4S;
      else if (   fourcc == RDDS_FOURCC('A','T','I','2')
               || fourcc == RDDS_FOURCC('B','C','5','U'))
         out->fmt = RDDS_FMT_BC5;
      else if (fourcc == RDDS_FOURCC('B','C','5','S'))
         out->fmt = RDDS_FMT_BC5S;
      else if (fourcc >= 114 && fourcc <= 116) /* float R/RG/RGBA */
         rdds_dxgi_masks(fourcc == 114 ? 41 : (fourcc == 115 ? 16 : 2), out);
      else if (fourcc >= 111 && fourcc <= 113) /* half-float R/RG/RGBA */
         rdds_dxgi_masks(fourcc == 111 ? 54 : (fourcc == 112 ? 34 : 10), out);
      else if (fourcc == 110) /* D3DFMT_Q16W16V16U16 */
         rdds_dxgi_masks(13, out);
      else if (fourcc == 36) /* D3DFMT_A16B16G16R16 */
         rdds_dxgi_masks(11, out);
      else if (fourcc == RDDS_FOURCC('A','Y','U','V'))
         rdds_dxgi_masks(100, out);
      else if (fourcc == RDDS_FOURCC('Y','4','1','0'))
         rdds_dxgi_masks(101, out);
      else if (fourcc == RDDS_FOURCC('Y','4','1','6'))
         rdds_dxgi_masks(102, out);
      else if (fourcc == RDDS_FOURCC('N','V','1','2'))
         rdds_dxgi_masks(103, out);
      else if (fourcc == RDDS_FOURCC('P','0','1','0'))
         rdds_dxgi_masks(104, out);
      else if (fourcc == RDDS_FOURCC('P','0','1','6'))
         rdds_dxgi_masks(105, out);
      else if (fourcc == RDDS_FOURCC('Y','2','1','0')
            || fourcc == RDDS_FOURCC('Y','2','1','6'))
         rdds_dxgi_masks(fourcc == RDDS_FOURCC('Y','2','1','0')
               ? 108 : 109, out);
      else if (fourcc == RDDS_FOURCC('Y','U','Y','2')
            || fourcc == RDDS_FOURCC('U','Y','V','Y'))
      {
         rdds_dxgi_masks(107, out);
         if (fourcc == RDDS_FOURCC('U','Y','V','Y')) out->yuv_pair = 2;
      }
      else if (fourcc == RDDS_FOURCC('R','G','B','G')
            || fourcc == RDDS_FOURCC('G','R','G','B'))
         rdds_dxgi_masks(fourcc == RDDS_FOURCC('R','G','B','G')
               ? 68 : 69, out);
      else if (fourcc == RDDS_FOURCC('D','X','1','0'))
      {
         uint32_t dxgi;
         if (len < 148)
            return false;
         dxgi     = rdds_rd32(data + 128); /* dxgiFormat */
         out->fmt = rdds_from_dxgi(dxgi);
         off      = 148;                   /* skip DX10 header */
         if (out->fmt == RDDS_FMT_UNKNOWN)
         {
            uint32_t alpha = rdds_rd32(data + 144) & 7u;
            if (!rdds_dxgi_masks(dxgi, out))
               return false;
            if (rdds_rd32(data + 132) != 3 /* TEXTURE2D */
                  || (rdds_rd32(data + 136) & 4u) /* TEXTURECUBE */
                  || rdds_rd32(data + 140) != 1
                  || alpha > 3)
               return false;
            out->premul = (alpha == 2
                  && (out->amask != 0 || (out->float_bits
                        ? out->rgb_bits / out->float_bits == 4
                        : out->rgb_bits == 64)));
            out->opaque = (alpha == 3);
            if (alpha == 3) /* OPAQUE */
               out->amask = 0;
         }
      }
   }
   else if (pf_flags & RDDS_DDPF_BUMPLUMINANCE)
   {
      uint32_t bits = rdds_rd32(data + 88);
      uint32_t rmask = rdds_rd32(data + 92), gmask = rdds_rd32(data + 96);
      uint32_t bmask = rdds_rd32(data + 100);
      if (pf_flags != RDDS_DDPF_BUMPLUMINANCE || rdds_rd32(data + 104))
         return false;
      if (!((bits == 16 && rmask == 0x1F && gmask == 0x3E0 && bmask == 0xFC00)
            || (bits == 32 && rmask == 0xFF && gmask == 0xFF00 && bmask == 0xFF0000)))
         return false;
      out->fmt = RDDS_FMT_RGBA;
      out->rgb_bits = bits;
      out->rmask = rmask; out->gmask = gmask; out->bmask = bmask;
      out->snorm = 2;
   }
   else if (pf_flags & RDDS_DDPF_BUMPDUDV)
   {
      uint32_t bits = rdds_rd32(data + 88);
      uint32_t rmask = rdds_rd32(data + 92);
      uint32_t gmask = rdds_rd32(data + 96);
      uint32_t bmask = rdds_rd32(data + 100), amask = rdds_rd32(data + 104);
      if (pf_flags == (RDDS_DDPF_BUMPDUDV | RDDS_DDPF_ALPHAPIXELS)
            && bits == 32 && rmask == 0x3FF00000 && gmask == 0xFFC00
            && bmask == 0x3FF && amask == 0xC0000000u)
      {
         out->fmt = RDDS_FMT_RGBA;
         out->rgb_bits = bits;
         out->rmask = rmask; out->gmask = gmask;
         out->bmask = bmask; out->amask = amask;
         out->snorm = 3;
      }
      else if (pf_flags == RDDS_DDPF_BUMPDUDV && bits == 32
            && rmask == 0xFF && gmask == 0xFF00
            && bmask == 0xFF0000 && amask == 0xFF000000u)
         rdds_dxgi_masks(31, out); /* Q8W8V8U8 -> R8G8B8A8_SNORM */
      else if (pf_flags != RDDS_DDPF_BUMPDUDV || bmask || amask)
         return false;
      else if (bits == 16 && rmask == 0xFF && gmask == 0xFF00)
         rdds_dxgi_masks(51, out); /* V8U8 -> R8G8_SNORM */
      else if (bits == 32 && rmask == 0xFFFF && gmask == 0xFFFF0000u)
         rdds_dxgi_masks(37, out); /* V16U16 -> R16G16_SNORM */
      else
         return false;
   }
   else if (pf_flags & RDDS_DDPF_ALPHA)
   {
      if (rdds_rd32(data + 88) != 8 || rdds_rd32(data + 104) != 0xFF)
         return false;
      out->fmt = RDDS_FMT_RGBA;
      out->rgb_bits = 8;
      out->amask = 0xFF;
   }
   else if (pf_flags & (RDDS_DDPF_RGB | RDDS_DDPF_LUMINANCE))
   {
      out->fmt       = RDDS_FMT_RGBA;
      out->luminance = (pf_flags & RDDS_DDPF_LUMINANCE) ? 1 : 0;
      out->rgb_bits  = rdds_rd32(data + 88);
      out->rmask     = rdds_rd32(data + 92);
      out->gmask     = rdds_rd32(data + 96);
      out->bmask     = rdds_rd32(data + 100);
      out->amask     = rdds_rd32(data + 104);
      /* 8/16/24/32 bpp, mask-described.  Packed 16-bit (565, 1555,
       * 4444, ...), 8-bit (L8/A8/R3G3B2) and luminance (L8/A8L8/L16)
       * all decode through the generic mask path; the wider two keep
       * their byte-shuffle fast path.  Odd depths are refused. */
      if (   out->rgb_bits != 8  && out->rgb_bits != 16
          && out->rgb_bits != 24 && out->rgb_bits != 32)
         return false;
   }
   if (out->fmt == RDDS_FMT_RGBA)
   {
      unsigned bytes = out->rgb_bits >> 3;
      size_t packed, rows = out->height;
      if (bytes && (size_t)out->width > (size_t)-1 / bytes)
         return false;
      packed = rdds_row_bytes(out);
      if ((out->rgb_pair || out->yuv_pair) && (out->width & 1u))
         return false;
      if (out->yuv_planar)
      {
         if ((out->width | out->height) & 1u)
            return false;
         if ((size_t)(out->height / 2u) > (size_t)-1 - rows)
            return false;
         rows += out->height / 2u;
      }
      out->row_pitch = (rdds_rd32(data + 8) & RDDS_DDSD_PITCH)
            ? (size_t)rdds_rd32(data + 20) : packed;
      if (out->row_pitch < packed)
         return false;
      /* Only bytes through the last texel are read; trailing row
       * padding need not be resident. Planar rows include the full Y
       * plane and the UV plane. Guard their combined strided span. */
      if (rows - 1u > ((size_t)-1 - packed) / out->row_pitch)
         return false;
   }

   if (out->fmt == RDDS_FMT_UNKNOWN)
      return false;

   out->data_offset = off;
   return true;
}

static INLINE uint32_t rdds_pack(unsigned r, unsigned g, unsigned b,
      unsigned a, bool supports_rgba)
{
   if (supports_rgba)
      return   ((uint32_t)a << 24) | ((uint32_t)b << 16)
             | ((uint32_t)g << 8)  |  (uint32_t)r;
   return      ((uint32_t)a << 24) | ((uint32_t)r << 16)
             | ((uint32_t)g << 8)  |  (uint32_t)b;
}

static INLINE unsigned rdds_unpremul(unsigned c, unsigned a)
{
   unsigned v;
   if (a == 0)
      return 0;
   v = (c * 255u + (a >> 1)) / a;
   return (v > 255u) ? 255u : v;
}

static INLINE uint32_t rdds_pack_uncompressed(unsigned r, unsigned g,
      unsigned b, unsigned a, bool supports_rgba, int premul)
{
   if (premul)
   {
      r = rdds_unpremul(r, a);
      g = rdds_unpremul(g, a);
      b = rdds_unpremul(b, a);
   }
   return rdds_pack(r, g, b, a, supports_rgba);
}

/* Accepted DX10 masks have at most ten colour and eight alpha bits. */
static INLINE unsigned rdds_unpremul_mask(unsigned v, unsigned maxval,
      unsigned a, unsigned amax)
{
   unsigned numerator, denominator;
   if (!a || !maxval)
      return 0;
   numerator = v * amax * 255u;
   denominator = maxval * a;
   if (numerator >= denominator * 255u)
      return 255u;
   return (numerator + denominator / 2u) / denominator;
}

static INLINE uint8_t rdds_float_to_u8(float f)
{
   int v;
   if (f <= 0.0f)
      return 0;
   if (f >= 1.0f)
      return 255;
   v = (int)(f * 255.0f + 0.5f);
   if (v < 0)   v = 0;
   if (v > 255) v = 255;
   return (uint8_t)v;
}

/* Sanitize floating-point colour: drop NaN, clamp to [0, max-half]. */
static INLINE float rdds_sanitize(float c)
{
   if (c != c)
      c = 0.0f;
   if (c < 0.0f)
      c = 0.0f;
   if (c > 65504.0f)
      c = 65504.0f;
   return c;
}

/* Extended Reinhard tone-map, white-pointed at the image's peak channel
 * value (passed as inv_white2 = 1/white^2). With
 * white >= 1 the operator never brightens a value, maps the peak to 1.0,
 * and rolls highlights above 1.0 into range instead of clipping them to
 * white.  Only invoked when the image actually exceeds 1.0, so SDR-range
 * colour is quantized unchanged. c is assumed clamped to [0, 65504]. */
static INLINE float rdds_tonemap(float c, float inv_white2)
{
   return c * (1.0f + c * inv_white2) / (1.0f + c);
}

static INLINE float rdds_half_sample(const uint8_t *p)
{
   unsigned code = RDDS_RL16(p);
   /* Classify bits before float conversion, including with finite-math. */
   if ((code & 0x8000u) || code > 0x7C00u)
      return 0.0f;
   if (code == 0x7C00u) code = 0x7BFFu;
   return rdds_bcdec__half_to_float_quick((unsigned short)code);
}

static INLINE float rdds_float_sample(const uint8_t *p, unsigned bits)
{
   union { uint32_t u; float f; } value;
   uint32_t code;
   if (bits == 16) return rdds_half_sample(p);
   code = rdds_rd32(p);
   if ((code & 0x80000000u) || code > 0x7F800000u)
      return 0.0f;
   value.u = code == 0x7F800000u ? 0x7F7FFFFFu : code;
   return value.f;
}

static INLINE float rdds_float_color(const uint8_t *p, unsigned bits)
{
   float value = rdds_float_sample(p, bits);
   return value > 65504.0f ? 65504.0f : value;
}

static INLINE void rdds_float_rgba(const rdds_info_t *info,
      const uint8_t *p, float rgba[4])
{
   unsigned c, step = info->float_bits >> 3;
   float a = info->opaque ? 1.0f : rdds_float_sample(p + 3 * step,
         info->float_bits);
   for (c = 0; c < 3; c++)
   {
      float value = rdds_float_sample(p + c * step, info->float_bits);
      if (info->premul)
      {
         if (a <= 0.0f) value = 0.0f;
         /* Bound division before tiny alpha can overflow. */
         else if (a < 1.0f && value > 65504.0f * a) value = 65504.0f;
         else value /= a;
      }
      rgba[c] = value > 65504.0f ? 65504.0f : value;
   }
   rgba[3] = a > 1.0f ? 1.0f : a;
}

static INLINE float rdds_packed_ufloat(unsigned code, unsigned shift)
{
   unsigned half = code << shift;
   if (half > 0x7C00u) return 0.0f;
   if (half == 0x7C00u) half = 0x7BFFu;
   return rdds_bcdec__half_to_float_quick((unsigned short)half);
}

static INLINE void rdds_packed_float_rgb(const rdds_info_t *info,
      const uint8_t *p, float rgba[4])
{
   uint32_t word = rdds_rd32(p);
   if (info->packed_float == 26)
   {
      rgba[0] = rdds_packed_ufloat(word & 0x7FFu, 4);
      rgba[1] = rdds_packed_ufloat((word >> 11) & 0x7FFu, 4);
      rgba[2] = rdds_packed_ufloat(word >> 22, 5);
   }
   else
   {
      union { uint32_t u; float f; } scale;
      /* RGB9E5 stores mantissa * 2^(shared exponent - 24). */
      scale.u = ((word >> 27) + 103u) << 23;
      rgba[0] = (float)(word & 511u) * scale.f;
      rgba[1] = (float)((word >> 9) & 511u) * scale.f;
      rgba[2] = (float)((word >> 18) & 511u) * scale.f;
   }
   rgba[3] = 1.0f;
}

static void rdds_rows_float_scan(const rdds_info_t *info, const uint8_t *data,
      unsigned y0, unsigned y1, float *maxc)
{
   unsigned w = info->width, channels = info->rgb_bits / info->float_bits;
   unsigned step = info->float_bits >> 3;
   unsigned x, y, c;
   float peak = *maxc;
   for (y = y0; y < y1; y++)
   {
      const uint8_t *p = data + info->data_offset + (size_t)y * info->row_pitch;
      for (x = 0; x < w; x++, p += channels * step)
      {
         if (info->packed_float || channels == 4)
         {
            float rgba[4];
            if (info->packed_float) rdds_packed_float_rgb(info, p, rgba);
            else rdds_float_rgba(info, p, rgba);
            for (c = 0; c < 3; c++)
               if (rgba[c] > peak) peak = rgba[c];
         }
         else
            for (c = 0; c < channels; c++)
            {
               float value = rdds_float_color(p + c * step, info->float_bits);
               if (value > peak) peak = value;
            }
      }
   }
   *maxc = peak;
}

static void rdds_rows_float_pack(const rdds_info_t *info, const uint8_t *data,
      uint32_t *out, unsigned y0, unsigned y1, int hdr, float inv_white2,
      bool supports_rgba)
{
   unsigned w = info->width, bytes = info->rgb_bits >> 3;
   unsigned step = info->float_bits >> 3, channels = info->rgb_bits / info->float_bits;
   unsigned x, y;
   for (y = y0; y < y1; y++)
   {
      const uint8_t *p = data + info->data_offset + (size_t)y * info->row_pitch;
      uint32_t *o = out + (size_t)y * w;
      for (x = 0; x < w; x++, p += bytes)
      {
         float rgba[4];
         unsigned c;
         if (info->packed_float)
            rdds_packed_float_rgb(info, p, rgba);
         else if (channels == 4)
            rdds_float_rgba(info, p, rgba);
         else
         {
            rgba[0] = rdds_float_color(p, info->float_bits);
            rgba[1] = channels >= 2 ? rdds_float_color(p + step, info->float_bits) : 0.0f;
            rgba[2] = channels == 3 ? rdds_float_color(p + 2 * step, info->float_bits) : 0.0f;
            rgba[3] = 1.0f;
         }
         if (hdr)
            for (c = 0; c < 3; c++)
               rgba[c] = rdds_tonemap(rgba[c], inv_white2);
         o[x] = rdds_pack(rdds_float_to_u8(rgba[0]),
               rdds_float_to_u8(rgba[1]), rdds_float_to_u8(rgba[2]),
               rdds_float_to_u8(rgba[3]), supports_rgba);
      }
   }
}

/* mask -> shift/scale helper for the uncompressed path */
static INLINE unsigned rdds_mask_shift(uint32_t mask)
{
   unsigned s = 0;
   if (!mask)
      return 0;
   while (!(mask & 1u))
   {
      mask >>= 1;
      s++;
   }
   return s;
}

static INLINE unsigned rdds_mask_bits(uint32_t mask, unsigned shift)
{
   unsigned n = 0;
   mask >>= shift;
   while (mask & 1u)
   {
      mask >>= 1;
      n++;
   }
   return n;
}

static INLINE unsigned rdds_scale_to_8(unsigned v, unsigned bits)
{
   unsigned max;
   if (bits == 0)
      return 0;
   if (bits >= 8)
      return (v >> (bits - 8)) & 0xffu;
   /* Linear expansion to 0..255 with nearest-integer rounding. */
   max = (1u << bits) - 1u;
   return (v * 255u + (max >> 1)) / max;
}

/* Decode one 4x4 block of format 'fmt' at 'src' into a tight RGBA8
 * scratch 'rgba' (16 texels * 4 bytes, row-major). */
static void rdds_decode_block(enum rdds_fmt fmt, const uint8_t *src,
      uint8_t *rgba)
{
   switch (fmt)
   {
      case RDDS_FMT_BC1:
         rdds_bcdec_bc1(src, rgba, 16);
         break;
      case RDDS_FMT_BC2:
      case RDDS_FMT_BC2_PM:
         rdds_bcdec_bc2(src, rgba, 16);
         break;
      case RDDS_FMT_BC3:
      case RDDS_FMT_BC3_PM:
         rdds_bcdec_bc3(src, rgba, 16);
         break;
      case RDDS_FMT_BC7:
         rdds_bcdec_bc7(src, rgba, 16);
         break;
      default:
         memset(rgba, 0, 64);
         break;
   }
}

/* Direct RGBA decoders for the small block formats.
 *
 * These write a fully-interior 4x4 block straight into the RGBA8 surface
 * with one 32-bit store per texel (versus bcdec's four byte stores and,
 * for BC2/BC3, a second pass over the block for alpha).  The 5/6-bit
 * endpoint expansion and the 2:1 endpoint mixes are pulled from small
 * constant tables that hold exactly bcdec's rounded results, so the
 * output is bit-identical to the stock two-pass path - the RGBA fast
 * path and the BGRA scratch path must agree for every texel, since the
 * same texture may be decoded under either video driver.  Verified by
 * the direct/scratch consistency check in the test harness. */

/* 5-bit -> 8-bit, exact bcdec expansion: (k*527+23)>>6 */
static const unsigned char rdds_e5[32] = {
    0,  8, 16, 25, 33, 41, 49, 58, 66, 74, 82, 90, 99,107,115,123,
  132,140,148,156,165,173,181,189,197,206,214,222,230,239,247,255
};
/* 6-bit -> 8-bit, exact bcdec expansion: (k*259+33)>>6 */
static const unsigned char rdds_e6[64] = {
    0,  4,  8, 12, 16, 20, 24, 28, 32, 36, 40, 45, 49, 53, 57, 61,
   65, 69, 73, 77, 81, 85, 89, 93, 97,101,105,109,113,117,121,125,
  130,134,138,142,146,150,154,158,162,166,170,174,178,182,186,190,
  194,198,202,206,210,215,219,223,227,231,235,239,243,247,251,255
};
/* derived 5-bit endpoint mix, index = 2*a+b (0..93): (k*351+61)>>7 */
static const unsigned char rdds_d5[94] = {
    0,  3,  5,  8, 11, 14, 16, 19, 22, 25, 27, 30, 33, 36, 38, 41,
   44, 47, 49, 52, 55, 58, 60, 63, 66, 69, 71, 74, 77, 80, 82, 85,
   88, 90, 93, 96, 99,101,104,107,110,112,115,118,121,123,126,129,
  132,134,137,140,143,145,148,151,154,156,159,162,165,167,170,173,
  175,178,181,184,186,189,192,195,197,200,203,206,208,211,214,217,
  219,222,225,228,230,233,236,239,241,244,247,250,252,255
};
/* derived 6-bit endpoint mix, index = 2*a+b (0..189): (k*2763+1039)>>11 */
static const unsigned char rdds_d6[190] = {
    0,  1,  3,  4,  5,  7,  8,  9, 11, 12, 13, 15, 16, 18, 19, 20,
   22, 23, 24, 26, 27, 28, 30, 31, 32, 34, 35, 36, 38, 39, 40, 42,
   43, 45, 46, 47, 49, 50, 51, 53, 54, 55, 57, 58, 59, 61, 62, 63,
   65, 66, 67, 69, 70, 72, 73, 74, 76, 77, 78, 80, 81, 82, 84, 85,
   86, 88, 89, 90, 92, 93, 94, 96, 97, 98,100,101,103,104,105,107,
  108,109,111,112,113,115,116,117,119,120,121,123,124,125,127,128,
  130,131,132,134,135,136,138,139,140,142,143,144,146,147,148,150,
  151,152,154,155,157,158,159,161,162,163,165,166,167,169,170,171,
  173,174,175,177,178,179,181,182,183,185,186,188,189,190,192,193,
  194,196,197,198,200,201,202,204,205,206,208,209,210,212,213,215,
  216,217,219,220,221,223,224,225,227,228,229,231,232,233,235,236,
  237,239,240,242,243,244,246,247,248,250,251,252,254,255
};

/* Build packed RGBA/BGRA reference colours for BC2/BC3's opaque mode.
 * The caller replaces the alpha bits. BC1 shares its colour and
 * punch-through logic with the byte-output decoder. */
static INLINE void rdds_bc_refcolors(const unsigned char *cp,
      unsigned int ref[4], int bgra)
{
   unsigned c0 = RDDS_RL16(cp), c1 = RDDS_RL16(cp + 2);
   unsigned r0 = (c0 >> 11) & 0x1F, g0 = (c0 >> 5) & 0x3F, b0 = c0 & 0x1F;
   unsigned r1 = (c1 >> 11) & 0x1F, g1 = (c1 >> 5) & 0x3F, b1 = c1 & 0x1F;

   ref[0] = 0xFF000000u | ((unsigned)rdds_e5[b0] << 16)
          | ((unsigned)rdds_e6[g0] << 8) | rdds_e5[r0];
   ref[1] = 0xFF000000u | ((unsigned)rdds_e5[b1] << 16)
          | ((unsigned)rdds_e6[g1] << 8) | rdds_e5[r1];
   ref[2] = 0xFF000000u | ((unsigned)rdds_d5[2 * b0 + b1] << 16)
          | ((unsigned)rdds_d6[2 * g0 + g1] << 8) | rdds_d5[2 * r0 + r1];
   ref[3] = 0xFF000000u | ((unsigned)rdds_d5[b0 + 2 * b1] << 16)
          | ((unsigned)rdds_d6[g0 + 2 * g1] << 8) | rdds_d5[r0 + 2 * r1];
   if (bgra) /* A<<24|R<<16|G<<8|B, for a BGRA surface */
   {
      int k;
      for (k = 0; k < 4; k++)
         ref[k] = (ref[k] & 0xFF00FF00u) | ((ref[k] >> 16) & 0xFFu)
                | ((ref[k] & 0xFFu) << 16);
   }
}

/* BC2: opaque colour + explicit 4-bit alpha, fused into one store.
 * bgra: the uint32 is A<<24|R<<16|G<<8|B instead of A<<24|B<<16|G<<8|R. */
RDDS_FORCE_INLINE void rdds_bcdec_bc2_fused(const void *compressedBlock,
      void *decompressedBlock, int destinationPitch, int bgra)
{
   const unsigned char *p = (const unsigned char*)compressedBlock;
   unsigned char       *dst = (unsigned char*)decompressedBlock;
   unsigned int         ref[4];
   unsigned int         ci = RDDS_RL32(p + 12);
   int                  i, j;

   rdds_bc_refcolors(p + 8, ref, bgra);
   for (i = 0; i < 4; ++i)
   {
      unsigned int arow = RDDS_RL16(p + 2 * i); /* four 4-bit alphas */
      uint32_t    *o    = (uint32_t*)dst;
      for (j = 0; j < 4; ++j)
      {
         /* colour already carries 0xFF alpha; overwrite it with the
          * expanded 4-bit nibble (n*17 == n*0x11) shifted into place. */
         o[j] = (ref[ci & 0x03] & 0x00FFFFFFu)
              | ((((arow >> (4 * j)) & 0x0Fu) * 17u) << 24);
         ci >>= 2;
      }
      dst += destinationPitch;
   }
}

/* BC3: opaque colour + smooth (interpolated) 8-value alpha, one store.
 * The alpha ramp rounds as rdds_bcdec__smooth_alpha_block does, so this
 * path and the scratch one agree for every texel. */
RDDS_FORCE_INLINE void rdds_bcdec_bc3_fused(const void *compressedBlock,
      void *decompressedBlock, int destinationPitch, int bgra)
{
   const unsigned char   *p = (const unsigned char*)compressedBlock;
   unsigned char         *dst = (unsigned char*)decompressedBlock;
   unsigned int           ref[4];
   unsigned int           ci;
   unsigned char          al[8];
   unsigned long long     blk = RDDS_RL64(p);   /* alpha block */
   unsigned long long     idx;
   int                    i, j;

   al[0] = (unsigned char)(blk & 0xFF);
   al[1] = (unsigned char)((blk >> 8) & 0xFF);
   if (al[0] > al[1])
   {
      al[2] = (unsigned char)((6 * al[0] +     al[1] + 3) / 7);
      al[3] = (unsigned char)((5 * al[0] + 2 * al[1] + 3) / 7);
      al[4] = (unsigned char)((4 * al[0] + 3 * al[1] + 3) / 7);
      al[5] = (unsigned char)((3 * al[0] + 4 * al[1] + 3) / 7);
      al[6] = (unsigned char)((2 * al[0] + 5 * al[1] + 3) / 7);
      al[7] = (unsigned char)((    al[0] + 6 * al[1] + 3) / 7);
   }
   else
   {
      al[2] = (unsigned char)((4 * al[0] +     al[1] + 2) / 5);
      al[3] = (unsigned char)((3 * al[0] + 2 * al[1] + 2) / 5);
      al[4] = (unsigned char)((2 * al[0] + 3 * al[1] + 2) / 5);
      al[5] = (unsigned char)((    al[0] + 4 * al[1] + 2) / 5);
      al[6] = 0x00;
      al[7] = 0xFF;
   }

   rdds_bc_refcolors(p + 8, ref, bgra);
   ci  = RDDS_RL32(p + 12);
   idx = blk >> 16;                              /* 16 * 3-bit indices */
   for (i = 0; i < 4; ++i)
   {
      uint32_t *o = (uint32_t*)dst;
      for (j = 0; j < 4; ++j)
      {
         o[j] = (ref[ci & 0x03] & 0x00FFFFFFu)
              | ((unsigned)al[idx & 0x07] << 24);
         ci  >>= 2;
         idx >>= 3;
      }
      dst += destinationPitch;
   }
}

static void rdds_bcdec_bc1_direct(const void *b, void *o, int pitch)
{ rdds_bcdec__color_block_order(b, o, pitch, 0, 0, 1); }
static void rdds_bcdec_bc1_direct_bgra(const void *b, void *o, int pitch)
{ rdds_bcdec__color_block_order(b, o, pitch, 0, 1, 1); }
static void rdds_bcdec_bc2_direct(const void *b, void *o, int pitch)
{ rdds_bcdec_bc2_fused(b, o, pitch, 0); }
static void rdds_bcdec_bc3_direct(const void *b, void *o, int pitch)
{ rdds_bcdec_bc3_fused(b, o, pitch, 0); }
static void rdds_bcdec_bc2_direct_bgra(const void *b, void *o, int pitch)
{ rdds_bcdec_bc2_fused(b, o, pitch, 1); }
static void rdds_bcdec_bc3_direct_bgra(const void *b, void *o, int pitch)
{ rdds_bcdec_bc3_fused(b, o, pitch, 1); }

/* Emit an edge (partially out-of-range) block from a decoded RGBA8
 * scratch into the surface with per-texel bounds tests.  Shared by every
 * path so the hot interior loops stay branch-free. */
static INLINE void rdds_emit_edge(const uint8_t *rgba, uint32_t *out,
      unsigned w, unsigned h, unsigned px0, unsigned py0, int premul,
      bool supports_rgba)
{
   unsigned ty, tx;
   for (ty = 0; ty < 4; ty++)
   {
      unsigned py = py0 + ty;
      if (py >= h)
         break;
      for (tx = 0; tx < 4; tx++)
      {
         unsigned px = px0 + tx;
         const uint8_t *p;
         unsigned r, g, b, a;
         if (px >= w)
            continue;
         p = &rgba[(ty * 4 + tx) * 4];
         r = p[0]; g = p[1]; b = p[2]; a = p[3];
         if (premul)
         {
            r = rdds_unpremul(r, a);
            g = rdds_unpremul(g, a);
            b = rdds_unpremul(b, a);
         }
         out[(size_t)py * w + px] = rdds_pack(r, g, b, a, supports_rgba);
      }
   }
}

/* Packed edge blocks need clipping, but no channel-byte conversion. */
static INLINE void rdds_emit_edge_packed(const uint32_t *pixels, uint32_t *out,
      unsigned w, unsigned h, unsigned px0, unsigned py0)
{
   unsigned rows = h - py0, cols = w - px0, y, x;
   if (rows > 4) rows = 4;
   if (cols > 4) cols = 4;
   for (y = 0; y < rows; y++)
   {
      uint32_t *o = out + (size_t)(py0 + y) * w + px0;
      for (x = 0; x < cols; x++)
         o[x] = pixels[y * 4 + x];
   }
}

/* Generate a specialized RGBA-output decoder per small BC format.  The
 * DECODE call is direct (not through a function pointer), so the block
 * decoder inlines into the loop and the interior case writes straight
 * into the surface with no scratch and no bounds test.  This is the hot
 * path for BC1/BC2/BC3 under an RGBA video driver. */
#define RDDS_GEN_ROWS_DIRECT(NAME, DECODE, BLOCKSZ)                        \
static void NAME(const rdds_info_t *info, const uint8_t *data,            \
      uint32_t *out, unsigned by0, unsigned by1)                          \
{                                                                         \
   unsigned  w        = info->width;                                      \
   unsigned  h        = info->height;                                     \
   size_t    base     = info->data_offset;                                \
   unsigned  blocks_x = (w + 3u) >> 2;                                    \
   int       pitch    = (int)(w * 4u);                                    \
   unsigned  bx, by;                                                      \
   uint32_t  scratch[16];  /* 4x4 packed pixels for clipped edge stores */ \
   for (by = by0; by < by1; by++)                                         \
   {                                                                      \
      unsigned py0     = by * 4u;                                         \
      int      row_int = (py0 + 4u <= h);                                 \
      const uint8_t *rowsrc = data + base                                 \
                            + (size_t)by * blocks_x * (BLOCKSZ);          \
      for (bx = 0; bx < blocks_x; bx++)                                   \
      {                                                                   \
         unsigned       px0 = bx * 4u;                                    \
         const uint8_t *src = rowsrc + (size_t)bx * (BLOCKSZ);            \
         if (row_int && px0 + 4u <= w)                                    \
            DECODE(src, (uint8_t*)(out + (size_t)py0 * w + px0), pitch);  \
         else                                                             \
         {                                                                \
            DECODE(src, scratch, 16);                                     \
            rdds_emit_edge_packed(scratch, out, w, h, px0, py0);          \
         }                                                                \
      }                                                                   \
   }                                                                      \
}

RDDS_GEN_ROWS_DIRECT(rdds_rows_bc1_rgba, rdds_bcdec_bc1_direct,  8u)
RDDS_GEN_ROWS_DIRECT(rdds_rows_bc2_rgba, rdds_bcdec_bc2_direct, 16u)
RDDS_GEN_ROWS_DIRECT(rdds_rows_bc3_rgba, rdds_bcdec_bc3_direct, 16u)

/* BGRA uses the same native packed-pixel contract on either byte order. */
RDDS_GEN_ROWS_DIRECT(rdds_rows_bc1_bgra, rdds_bcdec_bc1_direct_bgra,  8u)
RDDS_GEN_ROWS_DIRECT(rdds_rows_bc2_bgra, rdds_bcdec_bc2_direct_bgra, 16u)
RDDS_GEN_ROWS_DIRECT(rdds_rows_bc3_bgra, rdds_bcdec_bc3_direct_bgra, 16u)

/* BC4/BC5 (and BC4S/BC5S): one 8-texel ramp per channel per block,
 * turned into ready-made output pixels, so every texel is a table load
 * (an OR of two for BC5) stored straight into the surface - no block
 * scratch, no RGBA8 expansion and no repack, for interior and edge
 * blocks alike.  The pixels are rdds_pack values, so this serves RGBA
 * and BGRA drivers on either endianness.
 *
 * Signed endpoints are two's complement.  XOR 0x80 turns them into
 * value + 128, which keeps their order (the block's mode) and the ramp
 * (128 is a whole multiple of the 5 and 7 divisors), and -128 is -1.0
 * like -127 (D3D), so with lo = 1 it clamps to 1 before the compare.
 * The 4-value mode's -1.0/+1.0 entries are then lo and 255.  Shown as
 * value + 128: -1.0 -> 1, 0.0 -> 128, +1.0 -> 255; a channel the
 * format does not store is 0.0, so 128. */
static INLINE void rdds_bc45_ramp(unsigned long long blk, unsigned sflip,
      unsigned lo, uint32_t *al)
{
   uint32_t a0 = ((uint32_t)blk        & 0xFFu) ^ sflip;
   uint32_t a1 = ((uint32_t)(blk >> 8) & 0xFFu) ^ sflip;
   if (a0 < lo)
      a0 = lo;
   if (a1 < lo)
      a1 = lo;
   al[0] = a0;
   al[1] = a1;
   if (a0 > a1)
   {
      al[2] = (6 * a0 +     a1 + 3) / 7;
      al[3] = (5 * a0 + 2 * a1 + 3) / 7;
      al[4] = (4 * a0 + 3 * a1 + 3) / 7;
      al[5] = (3 * a0 + 4 * a1 + 3) / 7;
      al[6] = (2 * a0 + 5 * a1 + 3) / 7;
      al[7] = (    a0 + 6 * a1 + 3) / 7;
   }
   else
   {
      al[2] = (4 * a0 +     a1 + 2) / 5;
      al[3] = (3 * a0 + 2 * a1 + 2) / 5;
      al[4] = (2 * a0 + 3 * a1 + 2) / 5;
      al[5] = (    a0 + 4 * a1 + 2) / 5;
      al[6] = lo;
      al[7] = 0xFFu;
   }
}

/* two is a constant at each call site, so BC4 carries no green work */
static INLINE void rdds_rows_bc45(const rdds_info_t *info,
      const uint8_t *data, uint32_t *out, unsigned by0, unsigned by1,
      bool supports_rgba, int two)
{
   unsigned  w        = info->width;
   unsigned  h        = info->height;
   unsigned  blocks_x = (w + 3u) >> 2;
   size_t    bsize    = two ? 16u : 8u;
   int       snorm    = (info->fmt == RDDS_FMT_BC4S
                      || info->fmt == RDDS_FMT_BC5S);
   unsigned  sflip    = snorm ? 0x80u : 0u;
   unsigned  lo       = snorm ? 1u    : 0u;
   uint32_t  fill     = snorm ? 128u  : 0u;
   unsigned  rsh      = supports_rgba ? 0u  : 16u;
   unsigned  bsh      = supports_rgba ? 16u : 0u;
   uint32_t  base_px  = 0xFF000000u | (fill << bsh)
                      | (two ? 0u : (fill << 8));
   unsigned  bx, by, ty, tx, k;

   for (by = by0; by < by1; by++)
   {
      unsigned       py0    = by * 4u;
      unsigned       rows   = (py0 + 4u <= h) ? 4u : h - py0;
      const uint8_t *rowsrc = data + info->data_offset
                            + (size_t)by * blocks_x * bsize;
      for (bx = 0; bx < blocks_x; bx++)
      {
         const uint8_t     *src  = rowsrc + (size_t)bx * bsize;
         unsigned           px0  = bx * 4u;
         unsigned           cols = (px0 + 4u <= w) ? 4u : w - px0;
         unsigned long long rb   = RDDS_RL64(src);
         unsigned long long ri   = rb >> 16;
         unsigned long long gi   = 0;
         uint32_t           ramp[8], pr[8], pg[8];
         uint32_t          *o    = out + (size_t)py0 * w + px0;

         rdds_bc45_ramp(rb, sflip, lo, ramp);
         for (k = 0; k < 8; k++)
            pr[k] = base_px | (ramp[k] << rsh);
         if (two)
         {
            unsigned long long gb = RDDS_RL64(src + 8);
            gi = gb >> 16;
            rdds_bc45_ramp(gb, sflip, lo, ramp);
            for (k = 0; k < 8; k++)
               pg[k] = ramp[k] << 8;
         }

         if (rows == 4u && cols == 4u)
         {
            for (ty = 0; ty < 4; ty++, o += w)
               for (tx = 0; tx < 4; tx++)
               {
                  uint32_t px = pr[ri & 7u];
                  ri >>= 3;
                  if (two)
                  {
                     px |= pg[gi & 7u];
                     gi >>= 3;
                  }
                  o[tx] = px;
               }
         }
         else
         {
            for (ty = 0; ty < rows; ty++, o += w)
            {
               for (tx = 0; tx < cols; tx++)
               {
                  uint32_t px = pr[(ri >> (3u * tx)) & 7u];
                  if (two)
                     px |= pg[(gi >> (3u * tx)) & 7u];
                  o[tx] = px;
               }
               ri >>= 12;
               gi >>= 12;
            }
         }
      }
   }
}

static void rdds_rows_bc4(const rdds_info_t *info, const uint8_t *data,
      uint32_t *out, unsigned by0, unsigned by1, bool supports_rgba)
{ rdds_rows_bc45(info, data, out, by0, by1, supports_rgba, 0); }
static void rdds_rows_bc5(const rdds_info_t *info, const uint8_t *data,
      uint32_t *out, unsigned by0, unsigned by1, bool supports_rgba)
{ rdds_rows_bc45(info, data, out, by0, by1, supports_rgba, 1); }

/* Decode block rows [by0, by1) of a BCn surface into 'out'.  The caller
 * has already validated that the payload holds every block. */
static void rdds_rows_compressed(const rdds_info_t *info,
      const uint8_t *data, uint32_t *out, unsigned by0, unsigned by1,
      bool supports_rgba)
{
   uint8_t   rgba[64];
   unsigned  w          = info->width;
   unsigned  h          = info->height;
   size_t    base       = info->data_offset;
   unsigned  blocks_x   = (w + 3u) >> 2;
   unsigned  block_size = (info->fmt == RDDS_FMT_BC1
                        || info->fmt == RDDS_FMT_BC4
                        || info->fmt == RDDS_FMT_BC4S) ? 8u : 16u;
   unsigned  bx, by, ty, tx;
   int       premul     = (info->fmt == RDDS_FMT_BC2_PM
                        || info->fmt == RDDS_FMT_BC3_PM) ? 1 : 0;

   switch (info->fmt)
   {
      case RDDS_FMT_BC4:
      case RDDS_FMT_BC4S:
         rdds_rows_bc4(info, data, out, by0, by1, supports_rgba); return;
      case RDDS_FMT_BC5:
      case RDDS_FMT_BC5S:
         rdds_rows_bc5(info, data, out, by0, by1, supports_rgba); return;
      default:
         break;
   }

   /* Fast, specialized RGBA paths for the small block formats: the block
    * decoder inlines and interior blocks skip the scratch entirely. */
   if (supports_rgba && !premul)
   {
      switch (info->fmt)
      {
         case RDDS_FMT_BC1:
            rdds_rows_bc1_rgba(info, data, out, by0, by1); return;
         case RDDS_FMT_BC2:
            rdds_rows_bc2_rgba(info, data, out, by0, by1); return;
         case RDDS_FMT_BC3:
            rdds_rows_bc3_rgba(info, data, out, by0, by1); return;
         default:
            break; /* BC7 falls through to the scratch loop */
      }
   }
   else if (!premul)
   {
      switch (info->fmt)
      {
         case RDDS_FMT_BC1:
            rdds_rows_bc1_bgra(info, data, out, by0, by1); return;
         case RDDS_FMT_BC2:
            rdds_rows_bc2_bgra(info, data, out, by0, by1); return;
         case RDDS_FMT_BC3:
            rdds_rows_bc3_bgra(info, data, out, by0, by1); return;
         default:
            break;
      }
   }

   /* Byte-output scratch path for premultiplied formats and BC7.
    * Interior blocks skip per-texel bounds tests. */
   for (by = by0; by < by1; by++)
   {
      unsigned py0     = by * 4u;
      int      row_int = (py0 + 4u <= h);
      for (bx = 0; bx < blocks_x; bx++)
      {
         unsigned       px0 = bx * 4u;
         const uint8_t *src = data + base
                            + ((size_t)by * blocks_x + bx) * block_size;

         rdds_decode_block(info->fmt, src, rgba);

         if (row_int && px0 + 4u <= w)
         {
            uint32_t *obase = out + (size_t)py0 * w + px0;
            for (ty = 0; ty < 4; ty++)
            {
               const uint8_t *p = &rgba[ty * 16];
               uint32_t      *o = obase + (size_t)ty * w;
               if (premul)
               {
                  for (tx = 0; tx < 4; tx++, p += 4)
                  {
                     unsigned a = p[3];
                     o[tx] = rdds_pack(rdds_unpremul(p[0], a),
                           rdds_unpremul(p[1], a), rdds_unpremul(p[2], a),
                           a, supports_rgba);
                  }
               }
               else
               {
                  for (tx = 0; tx < 4; tx++, p += 4)
                     o[tx] = rdds_pack(p[0], p[1], p[2], p[3],
                           supports_rgba);
               }
            }
         }
         else
            rdds_emit_edge(rgba, out, w, h, px0, py0, premul, supports_rgba);
      }
   }
}

/* Decompose the header masks once, applying the default layout when the
 * file left them zero (24bpp BGR is common). */
static void rdds_masks_init(const rdds_info_t *info,
      rdds_rgba_masks_t *m)
{
   m->bpp = info->rgb_bits >> 3; /* 0 for R1 */
   m->rs  = rdds_mask_shift(info->rmask);
   m->gs  = rdds_mask_shift(info->gmask);
   m->bs  = rdds_mask_shift(info->bmask);
   m->as  = rdds_mask_shift(info->amask);
   m->rb  = rdds_mask_bits(info->rmask, m->rs);
   m->gb  = rdds_mask_bits(info->gmask, m->gs);
   m->bb  = rdds_mask_bits(info->bmask, m->bs);
   m->ab  = rdds_mask_bits(info->amask, m->as);
   m->lum = 0;
   m->premul = info->premul;
   m->snorm = info->snorm;
   m->xrbias = info->xrbias;

   /* Only the 24/32bpp RGB path has a sensible zero-mask default (BGR
    * 8-8-8); 8/16bpp files that omit masks are malformed and left as
    * decoded (channels stay zero).  Luminance never defaults here - it
    * carries an explicit R (luminance) mask. */
   if (!info->luminance && (m->bpp == 3 || m->bpp == 4)
         && !info->rmask && !info->gmask && !info->bmask)
   {
      m->bs = 0;  m->gs = 8;  m->rs = 16; m->as = 24;
      m->bb = m->gb = m->rb = 8;
      m->ab = (m->bpp == 4) ? 8 : 0;
   }

   /* Luminance: R holds the luminance channel, G/B are usually zero.
    * Replicate R across G and B so L8 / L16 read grey rather than red,
    * and A8L8 keeps its separate alpha mask.  If the file did supply
    * real G/B masks (unusual for a luminance surface) honour them. */
   if (info->luminance && !info->gmask && !info->bmask)
   {
      m->gs = m->bs = m->rs;
      m->gb = m->bb = m->rb;
      m->lum = 1;
   }

   m->rmax = (m->rb >= 32) ? 0xffffffffu : ((1u << m->rb) - 1u);
   m->gmax = (m->gb >= 32) ? 0xffffffffu : ((1u << m->gb) - 1u);
   m->bmax = (m->bb >= 32) ? 0xffffffffu : ((1u << m->bb) - 1u);
   m->amax = (m->ab >= 32) ? 0xffffffffu : ((1u << m->ab) - 1u);

   /* Byte-shuffle fast path: every present channel is exactly 8 bits
    * and byte-aligned, so decoding is a per-channel byte pick with no
    * scale.  Covers the dominant A8R8G8B8 / X8R8G8B8 / R8G8B8 files. */
   m->shuffle = 0;
   if (      (m->bpp == 4 || m->bpp == 3)
          &&  m->rb == 8 && m->gb == 8 && m->bb == 8
          && (m->rs & 7) == 0 && (m->gs & 7) == 0 && (m->bs & 7) == 0
          && (m->ab == 0 || (m->ab == 8 && (m->as & 7) == 0))
          &&  m->rs < (m->bpp * 8) && m->gs < (m->bpp * 8)
          &&  m->bs < (m->bpp * 8)
          && !m->lum && !m->snorm)
   {
      m->shuffle = 1;
      m->sh_r    = (unsigned char)(m->rs >> 3);
      m->sh_g    = (unsigned char)(m->gs >> 3);
      m->sh_b    = (unsigned char)(m->bs >> 3);
      m->sh_a    = (m->ab == 8) ? (unsigned char)(m->as >> 3)
                                : (unsigned char)0xFF;
   }
}

/* Signed preview channels use [-127,127] biased by 128, as BC4S/BC5S. */
static INLINE unsigned rdds_snorm_to_8(unsigned raw, unsigned bits)
{
   int32_t value;
   if (!bits) return 128;
   if (bits == 5)
   {
      value = raw >= 16 ? (int32_t)raw - 32 : (int32_t)raw;
      if (value < -15) value = -15;
      if (value < 0) return 128u - (unsigned)((-value * 127 + 7) / 15);
      return 128u + (unsigned)((value * 127 + 7) / 15);
   }
   if (bits == 10)
   {
      value = raw >= 512 ? (int32_t)raw - 1024 : (int32_t)raw;
      if (value < -511) value = -511;
      if (value < 0) return 128u - (unsigned)((-value * 127 + 255) / 511);
      return 128u + (unsigned)((value * 127 + 255) / 511);
   }
   if (bits == 8) return raw == 128 ? 1 : raw ^ 128;
   value = raw >= 32768 ? (int32_t)raw - 65536 : (int32_t)raw;
   if (value < -32767) value = -32767;
   if (value < 0)
      return 128u - (unsigned)((-value * 127 + 16383) / 32767);
   return 128u + (unsigned)((value * 127 + 16383) / 32767);
}

static INLINE unsigned rdds_snorm_restore(unsigned raw, unsigned bits,
      unsigned alpha)
{
   unsigned sign = 1u << (bits - 1), magnitude, amount;
   int32_t value = raw >= sign ? (int32_t)raw - (int32_t)(sign << 1)
         : (int32_t)raw;
   if (!alpha) return 128;
   if (value < -(int32_t)(sign - 1)) value = -(int32_t)(sign - 1);
   magnitude = value < 0 ? (unsigned)-value : (unsigned)value;
   amount = magnitude >= alpha ? 127u : (magnitude * 127u + alpha / 2u) / alpha;
   return value < 0 ? 128u - amount : 128u + amount;
}

static INLINE uint32_t rdds_snorm_rgba(unsigned r, unsigned g, unsigned b,
      unsigned a, unsigned bits, int premul, int opaque, bool supports_rgba)
{
   unsigned limit = (1u << (bits - 1)) - 1u;
   if (opaque) a = limit;
   else if (a > limit) a = 0;
   if (premul)
   {
      r = rdds_snorm_restore(r, bits, a);
      g = rdds_snorm_restore(g, bits, a);
      b = rdds_snorm_restore(b, bits, a);
   }
   else
   {
      r = rdds_snorm_to_8(r, bits);
      g = rdds_snorm_to_8(g, bits);
      b = rdds_snorm_to_8(b, bits);
   }
   a = (a * 255u + limit / 2u) / limit;
   return rdds_pack(r, g, b, a, supports_rgba);
}

/* XR colour is (code - 384) / 510; divisor is the 2-bit alpha or 3. */
static INLINE unsigned rdds_xr_to_8(unsigned code, unsigned divisor)
{
   unsigned numerator, denominator;
   if (code <= 384 || !divisor) return 0;
   numerator = (code - 384) * 765u;
   denominator = 510u * divisor;
   if (numerator >= denominator * 255u) return 255;
   return (numerator + denominator / 2u) / denominator;
}

/* Decode a single packed texel value through the mask description.  Used
 * to build the 8/16bpp lookup table and by the generic scalar path. */
static INLINE uint32_t rdds_decode_one(uint32_t px,
      const rdds_rgba_masks_t *m, bool supports_rgba)
{
   unsigned r, g, b, a;
   if (m->snorm == 4)
      return rdds_snorm_rgba((px >> m->rs) & m->rmax,
            (px >> m->gs) & m->gmax, (px >> m->bs) & m->bmax,
            (px >> m->as) & m->amax, 8, m->premul, !m->ab, supports_rgba);
   if (m->snorm)
   {
      r = rdds_snorm_to_8((px >> m->rs) & m->rmax, m->rb);
      g = rdds_snorm_to_8((px >> m->gs) & m->gmax, m->gb);
      if (m->snorm == 3)
      {
         b = rdds_snorm_to_8((px >> m->bs) & m->bmax, m->bb);
         a = rdds_scale_to_8((px >> m->as) & m->amax, m->ab);
         return rdds_pack(r, g, b, a, supports_rgba);
      }
      b = m->snorm == 2 ? rdds_scale_to_8((px >> m->bs) & m->bmax, m->bb) : 128;
      return rdds_pack(r, g, b, 255, supports_rgba);
   }
   if (m->xrbias)
   {
      unsigned raw_alpha = m->ab ? (px >> m->as) & m->amax : 3;
      unsigned divisor = m->premul ? raw_alpha : 3;
      r = rdds_xr_to_8((px >> m->rs) & m->rmax, divisor);
      g = rdds_xr_to_8((px >> m->gs) & m->gmax, divisor);
      b = rdds_xr_to_8((px >> m->bs) & m->bmax, divisor);
      return rdds_pack(r, g, b, raw_alpha * 85, supports_rgba);
   }
   r = rdds_scale_to_8((px >> m->rs) & m->rmax, m->rb);
   if (m->premul)
   {
      unsigned raw_alpha = (px >> m->as) & m->amax;
      r = rdds_unpremul_mask((px >> m->rs) & m->rmax, m->rmax,
            raw_alpha, m->amax);
      g = rdds_unpremul_mask((px >> m->gs) & m->gmax, m->gmax,
            raw_alpha, m->amax);
      b = rdds_unpremul_mask((px >> m->bs) & m->bmax, m->bmax,
            raw_alpha, m->amax);
      a = rdds_scale_to_8(raw_alpha, m->ab);
      return rdds_pack(r, g, b, a, supports_rgba);
   }
   if (m->lum)
      g = b = r;
   else
   {
      g = rdds_scale_to_8((px >> m->gs) & m->gmax, m->gb);
      b = rdds_scale_to_8((px >> m->bs) & m->bmax, m->bb);
   }
   a = m->ab ? rdds_scale_to_8((px >> m->as) & m->amax, m->ab) : 255u;
   return rdds_pack(r, g, b, a, supports_rgba);
}

/* Build the packed-value -> packed-RGBA table for an 8- or 16-bit
 * surface (256 or 65536 entries).  Returns NULL on OOM; the caller then
 * falls back to the scalar path. */
static uint32_t *rdds_build_lut(const rdds_rgba_masks_t *m,
      bool supports_rgba)
{
   unsigned  n = 1u << (m->bpp * 8);   /* 256 or 65536 */
   uint32_t *lut = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
   unsigned  i;
   if (!lut)
      return NULL;
   for (i = 0; i < n; i++)
      lut[i] = rdds_decode_one(i, m, supports_rgba);
   return lut;
}

/* Clamp before division so negative signed shifts are never needed. */
static INLINE unsigned rdds_yuv_clip(int value, unsigned shift)
{
   if (value <= 0) return 0;
   if ((unsigned)value >= (255u << shift)) return 255;
   return (unsigned)value >> shift;
}

static INLINE uint32_t rdds_yuv_pack(unsigned luma, int red, int green,
      int blue, bool supports_rgba)
{
   int scaled = 298 * ((int)luma - 16) + 128;
   return rdds_pack(rdds_yuv_clip(scaled + red, 8),
         rdds_yuv_clip(scaled + green, 8), rdds_yuv_clip(scaled + blue, 8),
         255, supports_rgba);
}

static INLINE uint32_t rdds_yuv16_pack(unsigned luma, int red, int green,
      int blue, bool supports_rgba)
{
   int scaled = 298 * ((int)luma - 4096) + 32768;
   return rdds_pack(rdds_yuv_clip(scaled + red, 16),
         rdds_yuv_clip(scaled + green, 16), rdds_yuv_clip(scaled + blue, 16),
         255, supports_rgba);
}

/* Keep fractional converted RGB until alpha restoration and final rounding. */
static INLINE unsigned rdds_yuv_alpha_channel(int value, unsigned a,
      unsigned amax, int premul)
{
   uint64_t numerator, denominator, result;
   if (!premul) return rdds_yuv_clip(value + 32768, 16);
   if (value <= 0 || !a) return 0;
   numerator = (uint64_t)(unsigned)value * amax;
   denominator = (uint64_t)a << 16;
   result = (numerator + denominator / 2u) / denominator;
   return result > 255u ? 255u : (unsigned)result;
}

static INLINE uint32_t rdds_yuv_alpha_pack(unsigned y, unsigned u,
      unsigned v, unsigned a, unsigned amax, int premul, int opaque,
      bool supports_rgba)
{
   int luma = 298 * ((int)y - 4096);
   int cb = (int)u - 32768, cr = (int)v - 32768;
   unsigned r, g, b;
   if (opaque) a = amax;
   r = rdds_yuv_alpha_channel(luma + 409 * cr, a, amax, premul);
   g = rdds_yuv_alpha_channel(luma - 100 * cb - 208 * cr, a, amax, premul);
   b = rdds_yuv_alpha_channel(luma + 516 * cb, a, amax, premul);
   return rdds_pack(r, g, b, (a * 255u + amax / 2u) / amax, supports_rgba);
}

static void rdds_rows_yuv_alpha(const rdds_info_t *info, const uint8_t *data,
      uint32_t *out, unsigned y0, unsigned y1, bool supports_rgba)
{
   unsigned x, y, w = info->width, bytes = info->rgb_bits / 8u;
   int format = info->yuv_alpha, premul = info->premul, opaque = info->opaque;
   size_t pitch = info->row_pitch, off = info->data_offset;
   for (y = y0; y < y1; y++)
   {
      const uint8_t *p = data + off + (size_t)y * pitch;
      uint32_t *o = out + (size_t)y * w;
      for (x = 0; x < w; x++, p += bytes)
      {
         uint32_t word = rdds_rd32(p);
         unsigned yy, u, v, a, amax;
         if (format == 100)
         {
            v = (word & 255u) << 8; u = ((word >> 8) & 255u) << 8;
            yy = ((word >> 16) & 255u) << 8; a = word >> 24; amax = 255;
         }
         else if (format == 101)
         {
            u = (word & 1023u) << 6; yy = ((word >> 10) & 1023u) << 6;
            v = ((word >> 20) & 1023u) << 6; a = word >> 30; amax = 3;
         }
         else
         {
            uint32_t va = rdds_rd32(p + 4);
            u = word & 65535u; yy = word >> 16;
            v = va & 65535u; a = va >> 16; amax = 65535;
         }
         o[x] = rdds_yuv_alpha_pack(yy, u, v, a, amax, premul, opaque, supports_rgba);
      }
   }
}

static void rdds_rows_yuv_planar(const rdds_info_t *info, const uint8_t *data,
      uint32_t *out, unsigned y0, unsigned y1, bool supports_rgba)
{
   unsigned x, y, w = info->width;
   int format = info->yuv_planar;
   size_t pitch = info->row_pitch;
   const uint8_t *base = data + info->data_offset;
   const uint8_t *uv = base + (size_t)info->height * pitch;
   for (y = y0; y < y1; y++)
   {
      const uint8_t *p = base + (size_t)y * pitch;
      const uint8_t *q = uv + (size_t)(y / 2u) * pitch;
      uint32_t *o = out + (size_t)y * w;
      if (format == 103)
         for (x = 0; x < w; x += 2, q += 2)
         {
            int u = (int)q[0] - 128, v = (int)q[1] - 128;
            int red = 409 * v, green = -100 * u - 208 * v, blue = 516 * u;
            o[x] = rdds_yuv_pack(p[x], red, green, blue, supports_rgba);
            o[x + 1] = rdds_yuv_pack(p[x + 1], red, green, blue, supports_rgba);
         }
      else
      {
         uint32_t mask = format == 104 ? 0xFFC0FFC0u : 0xFFFFFFFFu;
         for (x = 0; x < w; x += 2, p += 4, q += 4)
         {
            uint32_t yy = rdds_rd32(p) & mask, chroma = rdds_rd32(q) & mask;
            int u = (int)(chroma & 65535u) - 32768, v = (int)(chroma >> 16) - 32768;
            int red = 409 * v, green = -100 * u - 208 * v, blue = 516 * u;
            o[x] = rdds_yuv16_pack(yy & 65535u, red, green, blue, supports_rgba);
            o[x + 1] = rdds_yuv16_pack(yy >> 16, red, green, blue, supports_rgba);
         }
      }
   }
}

/* Decode pixel rows [y0, y1) of an uncompressed surface into 'out'. */
static void rdds_rows_uncompressed(const rdds_info_t *info,
      const rdds_rgba_masks_t *m, const uint8_t *data, uint32_t *out,
      unsigned y0, unsigned y1, bool supports_rgba,
      const uint32_t *lut)
{
   unsigned  bpp = m->bpp;
   int       premul = m->premul;
   unsigned  rs  = m->rs, gs = m->gs, bs = m->bs, as = m->as;
   unsigned  rb  = m->rb, gb = m->gb, bb = m->bb, ab = m->ab;
   unsigned  rmax = m->rmax, gmax = m->gmax, bmax = m->bmax, amax = m->amax;
   /* Hoisted deliberately: 'out' is a parameter here rather than a
    * fresh allocation, so the compiler can no longer prove it does not
    * alias *info, and reloads width / data_offset on every pixel.  That
    * cost about 20% of the uncompressed path when measured. */
   unsigned  w   = info->width;
   size_t    off = info->data_offset;
   size_t    pitch = info->row_pitch;
   unsigned  x, y;

   if (info->yuv_alpha)
   {
      rdds_rows_yuv_alpha(info, data, out, y0, y1, supports_rgba);
      return;
   }
   if (info->yuv_planar)
   {
      rdds_rows_yuv_planar(info, data, out, y0, y1, supports_rgba);
      return;
   }

   if (info->rgb_bits == 64)
   {
      int opaque = info->opaque;
      int signed_rgba = (info->snorm == 4);
      for (y = y0; y < y1; y++)
      {
         const uint8_t *p = data + off + (size_t)y * pitch;
         uint32_t *o = out + (size_t)y * w;
         for (x = 0; x < w; x++, p += 8)
         {
            uint32_t rg = rdds_rd32(p), ba = rdds_rd32(p + 4);
            unsigned r = rg & 0xFFFF, g = rg >> 16, b = ba & 0xFFFF;
            unsigned a = opaque ? 65535u : ba >> 16;
            if (signed_rgba)
            {
               o[x] = rdds_snorm_rgba(r, g, b, ba >> 16, 16, premul,
                     opaque, supports_rgba);
               continue;
            }
            if (premul)
            {
               r = rdds_unpremul(r, a);
               g = rdds_unpremul(g, a);
               b = rdds_unpremul(b, a);
            }
            else
            {
               r >>= 8; g >>= 8; b >>= 8;
            }
            o[x] = rdds_pack(r, g, b, a >> 8, supports_rgba);
         }
      }
      return;
   }

   if (info->rgb_bits == 1)
   {
      for (y = y0; y < y1; y++)
      {
         const uint8_t *p = data + off + (size_t)y * pitch;
         uint32_t *o = out + (size_t)y * w;
         for (x = 0; x < w; x++)
         {
            unsigned red = (p[x >> 3] >> (7u - (x & 7u))) & 1u;
            o[x] = rdds_pack(red * 255u, 0, 0, 255, supports_rgba);
         }
      }
      return;
   }

   if (info->yuv_pair >= 3)
   {
      uint32_t mask = info->yuv_pair == 3 ? 0xFFC0FFC0u : 0xFFFFFFFFu;
      for (y = y0; y < y1; y++)
      {
         const uint8_t *p = data + off + (size_t)y * pitch;
         uint32_t *o = out + (size_t)y * w;
         for (x = 0; x < w; x += 2, p += 8)
         {
            uint32_t yu = rdds_rd32(p) & mask, yv = rdds_rd32(p + 4) & mask;
            int u = (int)(yu >> 16) - 32768, v = (int)(yv >> 16) - 32768;
            int red = 409 * v, green = -100 * u - 208 * v, blue = 516 * u;
            o[x] = rdds_yuv16_pack(yu & 0xFFFF, red, green, blue, supports_rgba);
            o[x + 1] = rdds_yuv16_pack(yv & 0xFFFF, red, green, blue, supports_rgba);
         }
      }
      return;
   }

   if (info->yuv_pair)
   {
      unsigned luma = info->yuv_pair == 1 ? 0 : 1;
      unsigned chroma = luma ^ 1u;
      for (y = y0; y < y1; y++)
      {
         const uint8_t *p = data + off + (size_t)y * pitch;
         uint32_t *o = out + (size_t)y * w;
         for (x = 0; x < w; x += 2, p += 4)
         {
            int u = (int)p[chroma] - 128, v = (int)p[chroma + 2] - 128;
            int red = 409 * v, green = -100 * u - 208 * v, blue = 516 * u;
            o[x] = rdds_yuv_pack(p[luma], red, green, blue, supports_rgba);
            o[x + 1] = rdds_yuv_pack(p[luma + 2], red, green, blue, supports_rgba);
         }
      }
      return;
   }

   if (info->rgb_pair)
   {
      unsigned red = (info->rgb_pair == 1) ? 0 : 1;
      unsigned blue = red + 2, green = red ^ 1u;
      for (y = y0; y < y1; y++)
      {
         const uint8_t *p = data + off + (size_t)y * pitch;
         uint32_t *o = out + (size_t)y * w;
         for (x = 0; x < w; x += 2, p += 4)
         {
            o[x] = rdds_pack(p[red], p[green], p[blue], 255, supports_rgba);
            o[x + 1] = rdds_pack(p[red], p[green + 2], p[blue], 255,
                  supports_rgba);
         }
      }
      return;
   }

   /* Fastest path: 8/16bpp with a prebuilt packed-value table.  The row
    * loop is a single indexed load per texel - no shifts, scales or
    * masks - which makes the narrow formats memory-bound rather than
    * ALU-bound (and folds luminance replication and alpha into the
    * table for free). */
   if (lut)
   {
      if (bpp == 2)
      {
         for (y = y0; y < y1; y++)
         {
            const uint8_t *p = data + off + (size_t)y * pitch;
            uint32_t      *o = out + (size_t)y * w;
            for (x = 0; x < w; x++, p += 2)
               o[x] = lut[(unsigned)p[0] | ((unsigned)p[1] << 8)];
         }
      }
      else /* bpp == 1 */
      {
         for (y = y0; y < y1; y++)
         {
            const uint8_t *p = data + off + (size_t)y * pitch;
            uint32_t      *o = out + (size_t)y * w;
            for (x = 0; x < w; x++)
               o[x] = lut[p[x]];
         }
      }
      return;
   }

   /* Fast path: 8-bit byte-aligned channels (A8R8G8B8 / X8R8G8B8 /
    * R8G8B8).  The whole texel is a byte permutation - no shifts, no
    * scale, no per-channel masking.  This is the overwhelmingly common
    * uncompressed layout, so it carries the throughput of the path. */
   if (m->shuffle)
   {
      unsigned sr = m->sh_r, sg = m->sh_g, sb = m->sh_b;
      int      have_a = (m->sh_a != 0xFF);
      unsigned sa = have_a ? m->sh_a : 0;

      for (y = y0; y < y1; y++)
      {
         const uint8_t *p  = data + off + (size_t)y * pitch;
         uint32_t      *o  = out + (size_t)y * w;
         for (x = 0; x < w; x++, p += bpp)
         {
            unsigned r = p[sr], g = p[sg], b = p[sb];
            unsigned a = have_a ? p[sa] : 255u;
            o[x] = rdds_pack_uncompressed(r, g, b, a, supports_rgba, premul);
         }
      }
      return;
   }

   for (y = y0; y < y1; y++)
   {
      const uint8_t *rowp = data + off + (size_t)y * pitch;
      uint32_t      *o    = out + (size_t)y * w;
      for (x = 0; x < w; x++)
      {
         const uint8_t *p = rowp + (size_t)x * bpp;
         uint32_t px;
         unsigned r, g, b, a;
         switch (bpp)
         {
            case 4:  px = rdds_rd32(p); break;
            case 3:  px = (uint32_t)p[0] | ((uint32_t)p[1] << 8)
                                         | ((uint32_t)p[2] << 16); break;
            case 2:  px = (uint32_t)p[0] | ((uint32_t)p[1] << 8); break;
            default: px = (uint32_t)p[0]; break;
         }
         if (premul || m->snorm || m->xrbias)
         {
            o[x] = rdds_decode_one(px, m, supports_rgba);
            continue;
         }
         r = rdds_scale_to_8((px >> rs) & rmax, rb);
         if (m->lum)
            g = b = r;
         else
         {
            g = rdds_scale_to_8((px >> gs) & gmax, gb);
            b = rdds_scale_to_8((px >> bs) & bmax, bb);
         }
         a = ab ? rdds_scale_to_8((px >> as) & amax, ab) : 255u;
         o[x] = rdds_pack(r, g, b, a, supports_rgba);
      }
   }
}

/* BC6H HDR path: two passes over the compressed blocks (no large float
 * scratch).  Pass 1 finds the peak channel value; pass 2 tone-maps (only
 * if the image exceeds 1.0) and packs to the 8bpp surface.  Both are
 * sliced by block row, so the peak has to be accumulated across calls
 * in the handle rather than held in a local - pass 2 cannot start until
 * pass 1 has seen every block.
 *
 * Pass 1 decodes no texel: rdds_bcdec_bc6h_peak reads a block's indices
 * and evaluates its endpoint line only at each subset's smallest and
 * largest index in use, which gives the same peak.  Every decoded
 * channel is a finite half (at most 65504), so the clamp the texel
 * decode needs (rdds_sanitize) cannot change a peak that starts at 0. */
static void rdds_rows_bc6h_scan(const rdds_info_t *info,
      const uint8_t *data, unsigned by0, unsigned by1, float *maxc)
{
   unsigned  blocks_x  = (info->width + 3u) >> 2;
   int       is_signed = (info->fmt == RDDS_FMT_BC6H_SF16) ? 1 : 0;
   unsigned  bx, by;
   /* Accumulate in a local and store once: 'data' is a uint8_t pointer
    * and may alias *maxc as far as the compiler knows. */
   float     peak      = *maxc;

   for (by = by0; by < by1; by++)
   {
      unsigned       py0  = by * 4u;
      int            rows = (py0 + 4u <= info->height)
                          ? 4 : (int)(info->height - py0);
      const uint8_t *row  = data + info->data_offset
                          + (size_t)by * blocks_x * 16u;
      for (bx = 0; bx < blocks_x; bx++)
      {
         unsigned px0  = bx * 4u;
         int      cols = (px0 + 4u <= info->width)
                       ? 4 : (int)(info->width - px0);
         rdds_bcdec_bc6h_peak(row + (size_t)bx * 16u, is_signed,
               cols, rows, &peak);
      }
   }

   *maxc = peak;
}

/* Pass 2: tone-map (if HDR) + quantize + pack, block rows [by0, by1). */
static void rdds_rows_bc6h_pack(const rdds_info_t *info,
      const uint8_t *data, uint32_t *out, unsigned by0, unsigned by1,
      int hdr, float inv_white2, bool supports_rgba)
{
   float     f[48];
   unsigned  blocks_x  = (info->width + 3u) >> 2;
   int       is_signed = (info->fmt == RDDS_FMT_BC6H_SF16) ? 1 : 0;
   unsigned  bx, by, ty, tx;

   for (by = by0; by < by1; by++)
   {
      for (bx = 0; bx < blocks_x; bx++)
      {
         const uint8_t *src = data + info->data_offset
                            + ((size_t)by * blocks_x + bx) * 16u;
         rdds_bcdec_bc6h_float(src, f, 12, is_signed);
         for (ty = 0; ty < 4; ty++)
         {
            unsigned py = by * 4u + ty;
            if (py >= info->height)
               break;
            for (tx = 0; tx < 4; tx++)
            {
               unsigned px = bx * 4u + tx;
               unsigned i3;
               float    cr, cg, cb;
               if (px >= info->width)
                  continue;
               i3 = (ty * 4 + tx) * 3;
               cr = rdds_sanitize(f[i3 + 0]);
               cg = rdds_sanitize(f[i3 + 1]);
               cb = rdds_sanitize(f[i3 + 2]);
               if (hdr)
               {
                  cr = rdds_tonemap(cr, inv_white2);
                  cg = rdds_tonemap(cg, inv_white2);
                  cb = rdds_tonemap(cb, inv_white2);
               }
               out[py * info->width + px] = rdds_pack(
                     rdds_float_to_u8(cr), rdds_float_to_u8(cg),
                     rdds_float_to_u8(cb), 255u, supports_rgba);
            }
         }
      }
   }
}

/* Bytes of mip 0 payload the surface needs, 0 if the format is not
 * recognised (rdds_parse_header has already rejected that case). */
static size_t rdds_payload_needed(const rdds_info_t *info)
{
   unsigned blocks_x, blocks_y, block_size;

   if (info->fmt == RDDS_FMT_RGBA)
   {
      size_t rows = info->height;
      if (info->yuv_planar) rows += info->height / 2u;
      return (rows - 1u) * info->row_pitch + rdds_row_bytes(info);
   }

   blocks_x   = (info->width  + 3u) >> 2;
   blocks_y   = (info->height + 3u) >> 2;
   block_size = (info->fmt == RDDS_FMT_BC1
              || info->fmt == RDDS_FMT_BC4
              || info->fmt == RDDS_FMT_BC4S) ? 8u : 16u;
   return (size_t)blocks_x * (size_t)blocks_y * (size_t)block_size;
}

/* Abandon an in-flight sliced decode, freeing the partial surface.
 * The END path clears output_image first, transferring ownership to
 * the caller, so this only ever frees a surface nobody received. */
static void rdds_proc_reset(rdds_t *rdds)
{
   if (rdds->phase != RDDS_PHASE_IDLE)
   {
      free(rdds->output_image);
      rdds->output_image = NULL;
   }
   free(rdds->lut);
   rdds->lut    = NULL;
   rdds->phase  = RDDS_PHASE_IDLE;
   rdds->cursor = 0;
}

/* Parse, validate and allocate; leaves the handle ready to produce
 * rows.  Returns false on any error, having freed nothing the caller
 * owns. */
static bool rdds_begin(rdds_t *rdds, size_t size, bool supports_rgba)
{
   rdds_info_t *info = &rdds->info;
   size_t       needed, texels_per_row, step;
   int          is_bc6h;

   if (!rdds_parse_header(rdds->buff_data, size, info))
      return false;

   needed = rdds_payload_needed(info);
   if (size < info->data_offset || (size - info->data_offset) < needed)
      return false;

   rdds->output_image = (uint32_t*)malloc((size_t)info->width
         * (size_t)info->height * sizeof(uint32_t));
   if (!rdds->output_image)
      return false;

   is_bc6h = (info->fmt == RDDS_FMT_BC6H_UF16
           || info->fmt == RDDS_FMT_BC6H_SF16) ? 1 : 0;

   /* Row granularity: a block row covers four texel rows, a pixel row
    * one.  size_t throughout - width alone can approach the addressable
    * limit on a surface only one texel tall, so width * 4 would wrap in
    * unsigned. */
   if (info->fmt == RDDS_FMT_RGBA)
   {
      rdds_masks_init(info, &rdds->m);
      rdds->rows_total = info->height;
      texels_per_row   = (size_t)info->width;
      /* Mask-described 8/16bpp: a packed-value table turns the row loop into
       * a single load per texel. Skip R1, floats, pairs and wider pixels
       * (a 32-bit table would be 16 GiB) and tolerate OOM by falling
       * back to the scalar decode. */
      if (rdds->m.bpp && rdds->m.bpp <= 2 && !info->rgb_pair
            && !info->yuv_pair && !info->yuv_planar
            && !info->float_bits)
         rdds->lut = rdds_build_lut(&rdds->m, supports_rgba);
   }
   else
   {
      rdds->rows_total = (info->height + 3u) >> 2;
      texels_per_row   = (size_t)info->width * 4u;
   }

   step = (size_t)RDDS_TEXELS_PER_CALL / texels_per_row;
   if (step == 0)
      step = 1;
   if (step > rdds->rows_total)
      step = rdds->rows_total;
   rdds->rows_step  = (unsigned)step;

   rdds->len        = size;
   rdds->swap_rb    = supports_rgba ? 1 : 0;
   rdds->cursor     = 0;
   rdds->maxc       = 0.0f;
   rdds->inv_white2 = 0.0f;
   rdds->hdr        = 0;
   rdds->phase      = (is_bc6h || info->float_bits) ? RDDS_PHASE_SCAN : RDDS_PHASE_ROWS;
   return true;
}

int rdds_process_image(rdds_t *rdds, void **buf_data,
      size_t size, unsigned *width, unsigned *height,
      bool supports_rgba)
{
   unsigned end;

   if (buf_data)
      *buf_data = NULL;

   if (!rdds || !rdds->buff_data || !buf_data)
      return IMAGE_PROCESS_ERROR;

   if (rdds->phase == RDDS_PHASE_IDLE)
   {
      if (size > (size_t)INT_MAX)
         return IMAGE_PROCESS_ERROR;
      if (!rdds_begin(rdds, size, supports_rgba))
      {
         rdds_proc_reset(rdds);
         return IMAGE_PROCESS_ERROR;
      }
      *width  = rdds->info.width;
      *height = rdds->info.height;
      return IMAGE_PROCESS_NEXT;
   }

   *width  = rdds->info.width;
   *height = rdds->info.height;

   end = rdds->cursor + rdds->rows_step;
   if (end > rdds->rows_total)
      end = rdds->rows_total;

   if (rdds->phase == RDDS_PHASE_SCAN)
   {
      if (rdds->info.float_bits)
         rdds_rows_float_scan(&rdds->info, rdds->buff_data,
               rdds->cursor, end, &rdds->maxc);
      else
         rdds_rows_bc6h_scan(&rdds->info, rdds->buff_data,
               rdds->cursor, end, &rdds->maxc);
      rdds->cursor = end;
      if (rdds->cursor >= rdds->rows_total)
      {
         rdds->hdr        = (rdds->maxc > 1.0f) ? 1 : 0;
         rdds->inv_white2 = rdds->hdr
                          ? (1.0f / (rdds->maxc * rdds->maxc)) : 0.0f;
         rdds->cursor     = 0;
         rdds->phase      = RDDS_PHASE_ROWS;
      }
      return IMAGE_PROCESS_NEXT;
   }

   switch (rdds->info.fmt)
   {
      case RDDS_FMT_RGBA:
         if (rdds->info.float_bits)
            rdds_rows_float_pack(&rdds->info, rdds->buff_data,
                  rdds->output_image, rdds->cursor, end, rdds->hdr,
                  rdds->inv_white2, rdds->swap_rb ? true : false);
         else
            rdds_rows_uncompressed(&rdds->info, &rdds->m, rdds->buff_data,
                  rdds->output_image, rdds->cursor, end,
                  rdds->swap_rb ? true : false, rdds->lut);
         break;
      case RDDS_FMT_BC6H_UF16:
      case RDDS_FMT_BC6H_SF16:
         rdds_rows_bc6h_pack(&rdds->info, rdds->buff_data,
               rdds->output_image, rdds->cursor, end,
               rdds->hdr, rdds->inv_white2,
               rdds->swap_rb ? true : false);
         break;
      default:
         rdds_rows_compressed(&rdds->info, rdds->buff_data,
               rdds->output_image, rdds->cursor, end,
               rdds->swap_rb ? true : false);
         break;
   }

   rdds->cursor = end;
   if (rdds->cursor < rdds->rows_total)
      return IMAGE_PROCESS_NEXT;

   *buf_data          = rdds->output_image;
   rdds->output_image = NULL;   /* ownership -> caller */
   free(rdds->lut);             /* table was decode-scoped */
   rdds->lut          = NULL;
   rdds->phase        = RDDS_PHASE_IDLE;
   rdds->cursor       = 0;
   return IMAGE_PROCESS_END;
}

/* Report the BCn mip layout for direct GPU upload without decoding.
 * BC1/BC2/BC3/BC4/BC5/BC7 match the CPU path. DXT2/DXT4 (premultiplied),
 * BC4S/BC5S (signed channels), BC6H (HDR tone-map) and uncompressed DDS
 * use the normal decode-to-RGBA8 path. */
bool rdds_get_gpu_layout(rdds_t *rdds, size_t len, struct image_gpu_layout *out)
{
   rdds_info_t info;
   enum texture_gpu_format gfmt;
   unsigned block_size, count, i, w, h;
   size_t   off;

   if (!rdds || !rdds->buff_data || !out)
      return false;
   if (len < 128 || len > (size_t)INT_MAX)
      return false;
   if (!rdds_parse_header(rdds->buff_data, len, &info))
      return false;

   switch (info.fmt)
   {
      case RDDS_FMT_BC1: gfmt = TEXTURE_GPU_FORMAT_BC1; block_size = 8;  break;
      case RDDS_FMT_BC2: gfmt = TEXTURE_GPU_FORMAT_BC2; block_size = 16; break;
      case RDDS_FMT_BC3: gfmt = TEXTURE_GPU_FORMAT_BC3; block_size = 16; break;
      /* Sampled as (R,0,0,1) / (R,G,0,1), which is what the CPU decode
       * shows.  BC4S/BC5S stay on the CPU: a SNORM texture samples
       * -1..1, not the value + 128 the decoder shows. */
      case RDDS_FMT_BC4: gfmt = TEXTURE_GPU_FORMAT_BC4; block_size = 8;  break;
      case RDDS_FMT_BC5: gfmt = TEXTURE_GPU_FORMAT_BC5; block_size = 16; break;
      case RDDS_FMT_BC7: gfmt = TEXTURE_GPU_FORMAT_BC7; block_size = 16; break;
      default:
         return false;
   }

   /* dwMipMapCount lives at header offset 28; 0 means a single level. */
   count = rdds_rd32(rdds->buff_data + 28);
   if (count == 0)
      count = 1;
   if (count > IMAGE_MAX_MIPS)
      count = IMAGE_MAX_MIPS;

   w             = info.width;
   h             = info.height;
   off           = info.data_offset;
   out->format   = gfmt;
   out->num_mips = 0;

   for (i = 0; i < count; i++)
   {
      unsigned bx   = (w + 3u) >> 2;
      unsigned by   = (h + 3u) >> 2;
      size_t   size = (size_t)bx * (size_t)by * (size_t)block_size;

      if (off + size > len) /* truncated or partial chain: stop here */
         break;

      out->width[i]  = w;
      out->height[i] = h;
      out->offset[i] = off;
      out->size[i]   = size;
      out->num_mips  = i + 1;

      off += size;
      if (w == 1 && h == 1)
         break;
      w = (w > 1) ? (w >> 1) : 1u;
      h = (h > 1) ? (h >> 1) : 1u;
   }

   return out->num_mips > 0;
}

bool rdds_set_buf_ptr(rdds_t *rdds, void *data)
{
   if (!rdds)
      return false;
   /* Repointing the handle invalidates any decode still in flight. */
   rdds_proc_reset(rdds);
   rdds->buff_data = (uint8_t*)data;
   return true;
}

void rdds_free(rdds_t *rdds)
{
   /* A completed decode has handed its buffer to the caller, who owns
    * it; an abandoned one still holds a partial surface that would
    * otherwise leak, which rdds_proc_reset releases. */
   if (!rdds)
      return;
   rdds_proc_reset(rdds);
   free(rdds);
}

rdds_t *rdds_alloc(void)
{
   rdds_t *rdds = (rdds_t*)calloc(1, sizeof(*rdds));
   if (!rdds)
      return NULL;
   return rdds;
}

/* The block decoders, public: see rdds.h. */
void rdds_decode_block_bc1(const void *block, void *out, int pitch) { rdds_bcdec_bc1(block, out, pitch); }
void rdds_decode_block_bc2(const void *block, void *out, int pitch) { rdds_bcdec_bc2(block, out, pitch); }
void rdds_decode_block_bc3(const void *block, void *out, int pitch) { rdds_bcdec_bc3(block, out, pitch); }
void rdds_decode_block_bc7(const void *block, void *out, int pitch) { rdds_bcdec_bc7(block, out, pitch); }
void rdds_decode_block_bc1_bgra(const void *block, void *out, int pitch) { rdds_bcdec_bc1_bgra(block, out, pitch); }
void rdds_decode_block_bc2_bgra(const void *block, void *out, int pitch) { rdds_bcdec_bc2_bgra(block, out, pitch); }
void rdds_decode_block_bc3_bgra(const void *block, void *out, int pitch) { rdds_bcdec_bc3_bgra(block, out, pitch); }
