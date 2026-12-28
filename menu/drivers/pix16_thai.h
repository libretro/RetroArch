/* Pix16 Thai. Row masks adapted from evan64's bitmap6x10_tha.bin in
 * libretro/retroarch-assets (rgui/font). Bit zero is the left pixel.
 * Distinguish U+0E16 and U+0E2C from U+0E01 and U+0E1F, and add U+0E5B.
 * Copyright Roman Czyborra, Paul Hardy and GNU Unifont contributors.
 * SPDX-License-Identifier: OFL-1.1
 *
 * The SIL Open Font License version 1.1 is copied below, and is also
 * available with a FAQ at http://scripts.sil.org/OFL.
 *
 *
 * -----------------------------------------------------------
 * SIL OPEN FONT LICENSE Version 1.1 - 26 February 2007
 * -----------------------------------------------------------
 *
 * PREAMBLE
 * The goals of the Open Font License (OFL) are to stimulate worldwide
 * development of collaborative font projects, to support the font creation
 * efforts of academic and linguistic communities, and to provide a free and
 * open framework in which fonts may be shared and improved in partnership
 * with others.
 *
 * The OFL allows the licensed fonts to be used, studied, modified and
 * redistributed freely as long as they are not sold by themselves. The
 * fonts, including any derivative works, can be bundled, embedded,
 * redistributed and/or sold with any software provided that any reserved
 * names are not used by derivative works. The fonts and derivatives,
 * however, cannot be released under any other type of license. The
 * requirement for fonts to remain under this license does not apply
 * to any document created using the fonts or their derivatives.
 *
 * DEFINITIONS
 * "Font Software" refers to the set of files released by the Copyright
 * Holder(s) under this license and clearly marked as such. This may
 * include source files, build scripts and documentation.
 *
 * "Reserved Font Name" refers to any names specified as such after the
 * copyright statement(s).
 *
 * "Original Version" refers to the collection of Font Software components as
 * distributed by the Copyright Holder(s).
 *
 * "Modified Version" refers to any derivative made by adding to, deleting,
 * or substituting -- in part or in whole -- any of the components of the
 * Original Version, by changing formats or by porting the Font Software to a
 * new environment.
 *
 * "Author" refers to any designer, engineer, programmer, technical
 * writer or other person who contributed to the Font Software.
 *
 * PERMISSION & CONDITIONS
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of the Font Software, to use, study, copy, merge, embed, modify,
 * redistribute, and sell modified and unmodified copies of the Font
 * Software, subject to the following conditions:
 *
 * 1) Neither the Font Software nor any of its individual components,
 * in Original or Modified Versions, may be sold by itself.
 *
 * 2) Original or Modified Versions of the Font Software may be bundled,
 * redistributed and/or sold with any software, provided that each copy
 * contains the above copyright notice and this license. These can be
 * included either as stand-alone text files, human-readable headers or
 * in the appropriate machine-readable metadata fields within text or
 * binary files as long as those fields can be easily viewed by the user.
 *
 * 3) No Modified Version of the Font Software may use the Reserved Font
 * Name(s) unless explicit written permission is granted by the corresponding
 * Copyright Holder. This restriction only applies to the primary font name as
 * presented to the users.
 *
 * 4) The name(s) of the Copyright Holder(s) or the Author(s) of the Font
 * Software shall not be used to promote, endorse or advertise any
 * Modified Version, except to acknowledge the contribution(s) of the
 * Copyright Holder(s) and the Author(s) or with their explicit written
 * permission.
 *
 * 5) The Font Software, modified or unmodified, in part or in whole,
 * must be distributed entirely under this license, and must not be
 * distributed under any other license. The requirement for fonts to
 * remain under this license does not apply to any document created
 * using the Font Software.
 *
 * TERMINATION
 * This license becomes null and void if any of the above conditions are
 * not met.
 *
 * DISCLAIMER
 * THE FONT SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO ANY WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT
 * OF COPYRIGHT, PATENT, TRADEMARK, OR OTHER RIGHT. IN NO EVENT SHALL THE
 * COPYRIGHT HOLDER BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * INCLUDING ANY GENERAL, SPECIAL, INDIRECT, INCIDENTAL, OR CONSEQUENTIAL
 * DAMAGES, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF THE USE OR INABILITY TO USE THE FONT SOFTWARE OR FROM
 * OTHER DEALINGS IN THE FONT SOFTWARE.
 */

static const uint8_t pix16_thai_rows[][10] = {
   {  0,  0, 14, 17, 19, 18, 18, 18,  0,  0 }, /* U+0E01 */
   {  0,  0, 11, 11, 10,  9,  9,  6,  0,  0 }, /* U+0E02 */
   {  0,  0, 21, 23, 20, 18, 18, 12,  0,  0 }, /* U+0E03 */
   {  0,  0, 14, 17, 17, 23, 19, 17,  0,  0 }, /* U+0E04 */
   {  0,  0, 10, 21, 17, 23, 19, 17,  0,  0 }, /* U+0E05 */
   {  0,  0, 21, 23, 20, 18, 23, 11,  0,  0 }, /* U+0E06 */
   {  0,  0, 24, 24, 17, 18, 20, 24,  0,  0 }, /* U+0E07 */
   {  0,  0, 14, 17, 16, 20, 20, 12,  0,  0 }, /* U+0E08 */
   {  0,  0, 14, 17, 16, 19, 26, 22,  0,  0 }, /* U+0E09 */
   {  0, 16, 19, 11, 18, 17, 17, 14,  0,  0 }, /* U+0E0A */
   {  0, 16, 21, 15, 20, 18, 18, 12,  0,  0 }, /* U+0E0B */
   {  0,  0, 22, 21, 22, 21, 23, 27,  0,  0 }, /* U+0E0C */
   {  0,  0, 18, 21, 20, 21, 29, 17, 28,  0 }, /* U+0E0D */
   {  0,  0, 14, 17, 19, 18, 27, 23, 24,  0 }, /* U+0E0E */
   {  0,  0, 14, 17, 19, 18, 18, 27, 28,  0 }, /* U+0E0F */
   {  0,  0, 14,  1, 14, 16, 22, 24, 10, 20 }, /* U+0E10 */
   {  0,  0, 13, 23, 20, 18, 18, 18,  0,  0 }, /* U+0E11 */
   {  0,  0, 10, 21, 23, 21, 27, 25,  0,  0 }, /* U+0E12 */
   {  0,  0, 18, 21, 20, 21, 29, 21,  0,  0 }, /* U+0E13 */
   {  0,  0, 14, 17, 17, 21, 19, 17,  0,  0 }, /* U+0E14 */
   {  0,  0, 10, 21, 17, 21, 19, 17,  0,  0 }, /* U+0E15 */
   {  0,  0, 14, 17, 19, 18, 19, 19,  0,  0 }, /* U+0E16 */
   {  0,  0,  9, 21, 19, 17, 17, 17,  0,  0 }, /* U+0E17 */
   {  0,  0, 14,  1,  7, 10, 10,  4,  0,  0 }, /* U+0E18 */
   {  0,  0, 11, 11, 10,  9, 29, 26,  0,  0 }, /* U+0E19 */
   {  0,  0, 22, 22, 20, 18, 18, 12,  0,  0 }, /* U+0E1A */
   {  0, 16, 16, 22, 22, 20, 18, 12,  0,  0 }, /* U+0E1B */
   {  0,  0, 21, 21, 21, 21, 21, 26,  0,  0 }, /* U+0E1C */
   {  0, 16, 16, 21, 21, 21, 21, 26,  0,  0 }, /* U+0E1D */
   {  0,  0, 21, 21, 20, 21, 21, 26,  0,  0 }, /* U+0E1E */
   {  0, 16, 16, 21, 21, 20, 21, 26,  0,  0 }, /* U+0E1F */
   {  0,  0, 14, 17, 19, 18, 18, 19,  0,  0 }, /* U+0E20 */
   {  0,  0, 19, 19, 18, 18, 23, 11,  0,  0 }, /* U+0E21 */
   {  0,  0, 19, 19, 17, 18, 17, 14,  0,  0 }, /* U+0E22 */
   {  0,  0, 14,  1,  7,  8,  8, 12,  0,  0 }, /* U+0E23 */
   {  0,  0, 14, 17, 19, 18, 18, 18, 16,  0 }, /* U+0E24 */
   {  0,  0, 14, 17, 22, 25, 19, 19,  0,  0 }, /* U+0E25 */
   {  0,  0, 14, 17, 19, 18, 18, 19, 16,  0 }, /* U+0E26 */
   {  0,  0,  6,  9,  8,  8,  8, 12,  0,  0 }, /* U+0E27 */
   {  0, 16, 16, 14, 17, 23, 19, 17,  0,  0 }, /* U+0E28 */
   {  0,  0, 17, 17, 17, 29, 17, 14,  0,  0 }, /* U+0E29 */
   {  0, 16, 14, 17, 20, 26, 18, 18,  0,  0 }, /* U+0E2A */
   {  0,  0, 25,  9, 21, 19, 17, 17,  0,  0 }, /* U+0E2B */
   {  0, 24, 24, 21, 21, 20, 21, 26,  0,  0 }, /* U+0E2C */
   {  0,  0, 14, 17, 16, 19, 17, 31,  0,  0 }, /* U+0E2D */
   {  0, 16, 14, 23, 16, 19, 17, 31,  0,  0 }, /* U+0E2E */
   {  0,  0, 13, 11,  8,  8,  8,  8,  0,  0 }, /* U+0E2F */
   {  0,  0,  0, 10,  6, 10,  6,  0,  0,  0 }, /* U+0E30 */
   { 18, 30,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E31 */
   {  0,  0,  6,  9,  8,  8,  8,  8,  0,  0 }, /* U+0E32 */
   {  3,  3, 12, 18, 16, 16, 16, 16,  0,  0 }, /* U+0E33 */
   { 14, 17,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E34 */
   { 16, 31,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E35 */
   { 24, 31,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E36 */
   { 20, 31,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E37 */
   {  0,  0,  0,  0,  0,  0,  0,  0,  8, 24 }, /* U+0E38 */
   {  0,  0,  0,  0,  0,  0,  0,  0, 10, 30 }, /* U+0E39 */
   {  0,  0,  0,  0,  0,  0,  0,  0,  8,  0 }, /* U+0E3A */
   {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E3B */
   {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E3C */
   {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E3D */
   {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E3E */
   {  0, 15, 21, 21, 21, 15, 21, 15,  4,  0 }, /* U+0E3F */
   {  0,  0,  4,  4,  4,  4,  4,  4,  0,  0 }, /* U+0E40 */
   {  0,  0, 10, 10, 10, 10, 10, 26,  0,  0 }, /* U+0E41 */
   { 30, 31,  8,  8,  8,  8,  8, 24,  0,  0 }, /* U+0E42 */
   {  6,  9, 10,  8,  8,  8,  8, 24,  0,  0 }, /* U+0E43 */
   { 15,  8,  8,  8,  8,  8,  8, 24,  0,  0 }, /* U+0E44 */
   {  0,  0,  6,  9,  8,  8,  8,  8,  8,  8 }, /* U+0E45 */
   {  0,  0, 11, 23, 16, 16, 16, 16,  8,  0 }, /* U+0E46 */
   { 18, 13,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E47 */
   {  8,  8,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E48 */
   { 20, 28,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E49 */
   { 31, 27,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E4A */
   { 28,  8,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E4B */
   { 28, 12,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E4C */
   { 12, 12,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E4D */
   { 24, 24,  0,  0,  0,  0,  0,  0,  0,  0 }, /* U+0E4E */
   {  0,  0,  0, 14, 17, 21, 17, 14,  0,  0 }, /* U+0E4F */
   {  0,  0,  0, 14, 17, 17, 17, 14,  0,  0 }, /* U+0E50 */
   {  0,  0,  0, 14, 17, 22, 16, 14,  0,  0 }, /* U+0E51 */
   {  0,  1,  1, 17, 29, 21, 17, 14,  0,  0 }, /* U+0E52 */
   {  0,  0,  0, 10, 21, 21, 17, 19,  0,  0 }, /* U+0E53 */
   {  0, 16, 16, 14,  1, 13,  5, 30,  0,  0 }, /* U+0E54 */
   {  0, 28, 20, 14,  1,  9,  9, 30,  0,  0 }, /* U+0E55 */
   {  0,  0,  1, 10, 20, 16, 22, 14,  0,  0 }, /* U+0E56 */
   {  0, 16, 16, 20, 23, 21, 21, 13,  0,  0 }, /* U+0E57 */
   {  0,  0, 16, 14,  1, 17, 21, 27,  0,  0 }, /* U+0E58 */
   {  0, 16, 16, 22, 10,  5,  5,  9,  0,  0 }, /* U+0E59 */
   {  0,  0, 29, 27, 24, 24, 24, 24,  0,  0 }, /* U+0E5A */
   {  0,  0,  0, 10, 21, 21, 10,  0,  0,  0 }, /* U+0E5B */
};
