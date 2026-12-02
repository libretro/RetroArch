/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 libretro team */

#ifndef SWITCH2_CRASH_HANDLER_H
#define SWITCH2_CRASH_HANDLER_H

#ifdef __SWITCH2__

void switch2_crash_handler_init(void);
void switch2_crash_handler_deinit(void);

#else

static inline void switch2_crash_handler_init(void) { }
static inline void switch2_crash_handler_deinit(void) { }

#endif

#endif
