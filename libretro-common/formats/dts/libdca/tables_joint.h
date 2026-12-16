/*
 * DCA compatible decoder data
 * Copyright (C) 2004 Gildas Bazin
 * Copyright (c) 2006 Benjamin Larsson
 *
 * This file is part of FFmpeg.
 *
 * FFmpeg is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * FFmpeg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with FFmpeg; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

/* Joint-intensity scale factors (Q17), from FFmpeg dcadata.c at
 * a969c0ca8ab42e99afa652baf1b724a241893a39. See COPYING.LGPL2.1. */
#include <stdint.h>

static const uint32_t rdts_native_joint_scale_factors[129] = {
       3288,    3490,    3691,    3909,    4144,    4387,    4647,    4924,
       5218,    5528,    5855,    6199,    6568,    6963,    7374,    7810,
       8271,    8758,    9278,    9831,   10410,   11031,   11685,   12373,
      13103,   13883,   14705,   15578,   16500,   17482,   18514,   19613,
      20770,   22003,   23312,   24688,   26156,   27699,   29343,   31080,
      32925,   34871,   36943,   39133,   41448,   43906,   46506,   49258,
      52177,   55273,   58544,   62017,   65691,   69584,   73711,   78073,
      82703,   87602,   92795,   98289,  104111,  110285,  116820,  123740,
     131072,  138840,  147069,  155776,  165012,  174785,  185145,  196117,
     207735,  220042,  233086,  246894,  261523,  277017,  293434,  310823,
     329236,  348748,  369409,  391303,  414490,  439043,  465064,  492621,
     521805,  552725,  585475,  620170,  656920,  695843,  737073,  780745,
     827008,  876014,  927923,  982902, 1041144, 1102834, 1168181, 1237404,
    1310720, 1388382, 1470649, 1557790, 1650098, 1747876, 1851441, 1961147,
    2077355, 2200441, 2330825, 2468935, 2615232, 2770195, 2934335, 3108206,
    3292378, 3487463, 3694108, 3913000, 4144862, 4390455, 4650611, 4926176,
    5218066
};
