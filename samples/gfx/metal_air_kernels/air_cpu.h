/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef AIR_CPU_H
#define AIR_CPU_H
/* Runs a compute function of Metal's binary on the CPU, for the tests of
 * the kernels RetroArch ships that way: run.py has LLVM make this machine's
 * code of the very bytes, and air_cpu.c is what Metal's own functions do.
 * For x86-64 and GNU C. */
#include <stdint.h>

typedef uint32_t air_uint2 __attribute__((vector_size(8)));
typedef uint32_t air_uint3 __attribute__((vector_size(16)));   /* the fourth is nothing */
typedef float    air_float2 __attribute__((vector_size(8)));
typedef float    air_float4 __attribute__((vector_size(16)));  /* and of three */

/* A texture: four floats a texel. A write outside of it is counted. */
typedef struct air_cpu_texture
{
   float *texels;
   unsigned width, height, outside;
} air_cpu_texture_t;

typedef struct air_cpu_at
{
   air_uint3 thread, group;
   uint32_t index;
} air_cpu_at_t;

/* One thread of a kernel: calls the function with its arguments */
typedef void (*air_cpu_thread_t)(void *user, const air_cpu_at_t *at);

/* Every thread of @x by @y by @z groups of @tx by @ty threads, group by
 * group: up to a barrier the first thread first, and after it the last,
 * so one that relies on the order is seen; one that has none is run without
 * the stacks they take. Returns 0 where not every
 * thread of a group came to the same barriers. */
int air_cpu_dispatch(air_cpu_thread_t thread, void *user, int barriers,
      unsigned x, unsigned y, unsigned z, unsigned tx, unsigned ty);
#endif
