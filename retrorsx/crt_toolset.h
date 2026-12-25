/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RETRORSX_CRT_TOOLSET_H
#define RETRORSX_CRT_TOOLSET_H

#define CRT_TOOLSET_SELF "/dev_hdd0/game/" EMULATOR_CONTENT_DIR "/USRDIR/crt.SELF"

extern int retrorsx_crt_requested;
const char *retrorsx_crt_check(void);

#endif
