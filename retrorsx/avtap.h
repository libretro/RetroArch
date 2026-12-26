/* RetroRSX: live sound and video measurement over the network, for debug builds
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Only with -DHAVE_AVTAP (AVTAP=1 scripts/build.sh). Anyone on the network can listen in: never in a release.
 * The other end is scripts/ps3-test/avtap.py in the packaging repository. */
#ifndef RETRORSX_AVTAP_H
#define RETRORSX_AVTAP_H

#include <stddef.h>
#include <stdint.h>

#ifdef HAVE_AVTAP
void avtap_start(void); /* any driver's init; does nothing the second time */
void avtap_stop(void);  /* before the program ends or starts another */

/* Audio output thread: one block, right after it went to the audio port */
void avtap_audio(const float *block, unsigned frames, unsigned channels, int underrun);

/* Flip handler: the picture on the TV has just changed */
void avtap_flip(void);
/* Thread that draws: a frame call, fresh when the core drew something new */
void avtap_core_frame(int fresh);
/* Thread that draws: the finished picture at this RSX offset, before its flip is queued */
void avtap_picture(void *context, uint32_t offset, unsigned width, unsigned height);
#else
#define avtap_start() ((void)0)
#define avtap_stop() ((void)0)
#define avtap_audio(block, frames, channels, underrun) ((void)0)
#define avtap_flip() ((void)0)
#define avtap_core_frame(fresh) ((void)0)
#define avtap_picture(context, offset, width, height) ((void)0)
#endif

#endif
