The optional native DTS decoder is derived from VideoLAN libdca commit
95c4bd8baee808ec563120f463111e2cd6cd240e, under GPL-2.0-or-later.
Original copyright and license notices are preserved; COPYING contains GPLv2.
The MIT frame parser rdts.c remains independent of this optional decoder.

Source: https://code.videolan.org/videolan/libdca

Adaptations: bounded readers over borrowed packed input; decoder-owned scratch
and output; rejected invalid dimensions, scale indices, Huffman and block codes;
mask-ordered PCM; exact fractional quantization constants; native reset API;
removed downmix, logging, unchecked aligned reads and unused public ABI.
Partial 256-sample blocks are refused. Joint-intensity uses bounded source
indices, absolute Huffman/raw scales and high-band reconstruction.
Sum/difference stereo is reconstructed after synthesis. LFE FIR history uses
a fixed window across all audio subframes, including short 256-sample frames.

Tables retain the original libdca names with an rdts_native_ prefix for
amalgamated builds. No network access or generator is required at build time.

The joint-intensity Q17 scale table in tables_joint.h is from FFmpeg
libavcodec/dcadata.c, revision a969c0ca8ab42e99afa652baf1b724a241893a39,
under LGPL-2.1-or-later; its original notice and COPYING.LGPL2.1 are included.
