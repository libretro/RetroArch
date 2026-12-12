/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef VULKAN_H264_REFERENCE_H
#define VULKAN_H264_REFERENCE_H

#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>

/* NVIDIA 617.42 on RTX 5090 needs FrameNumWrap for Baseline POC 2
 * and default POC 0 reference lists. Explicit POC 0 list modifications
 * need raw frame_num. Other devices and long-term indices stay raw. */
static INLINE bool vulkan_h264_reference_wrap_driver(unsigned vendor,
      unsigned device, unsigned driver)
{
   return vendor == 0x10de && device == 0x2b85
      && driver == ((617u << 22) | (42u << 14));
}

static INLINE uint16_t vulkan_h264_reference_frame_num(unsigned frame_num,
      unsigned current, unsigned log2_max_frame_num, unsigned poc_type,
      unsigned profile_idc, bool long_term, bool wrap_driver,
      bool list_modifications)
{
   if (wrap_driver
         && ((profile_idc == 66 && poc_type == 2)
            || (poc_type == 0 && !list_modifications))
         && !long_term && frame_num > current
         && log2_max_frame_num >= 4 && log2_max_frame_num <= 16)
      return (uint16_t)((int)frame_num - (1 << log2_max_frame_num));
   return (uint16_t)frame_num;
}
#endif
