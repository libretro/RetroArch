/* Copyright (c) 2026 libretro contributors
 *
 * SPDX-License-Identifier: Apache-2.0 OR MIT
 *
 * The atomics the loader publishes its runtime and its active instance
 * with: each is one pointer, acquire-loaded by readers and moved by
 * compare-exchange. An unloaded runtime waits on a retire stack until no
 * call can still hold it.
 */

#ifndef LOADER_LOCKFREE_H
#define LOADER_LOCKFREE_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <queues/mpsc_stack.h>

#if !defined(RETRO_ATOMIC_HAS_PTR)
#error "The OpenXR loader needs pointer atomics (RETRO_ATOMIC_HAS_PTR)."
#endif

#endif /* LOADER_LOCKFREE_H */
