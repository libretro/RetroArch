/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>

#include "air_cpu.h"

/* ---- threads and their barriers ---- */

#define AIR_CPU_THREADS 128
#define AIR_CPU_STACK   (64u * 1024u)

static struct
{
   ucontext_t main, thread[AIR_CPU_THREADS];
   air_cpu_at_t at[AIR_CPU_THREADS];
   unsigned char waits[AIR_CPU_THREADS];
   air_cpu_thread_t run;
   void *user;
   unsigned now;
   int direct;
} cpu;

static void entry(void)
{
   const unsigned i = cpu.now;
   cpu.waits[i] = 0;
   cpu.run(cpu.user, &cpu.at[i]);
   cpu.waits[i] = 0;
}

void air_barrier(int flags, int scope) __asm__("air.wg.barrier");
void air_barrier(int flags, int scope)
{
   const unsigned i = cpu.now;
   (void)flags; (void)scope;
   if (cpu.direct)
      abort(); /* a kernel said to have none */
   cpu.waits[i] = 1;
   swapcontext(&cpu.thread[i], &cpu.main);
}

static unsigned char *stacks;

/* One group's threads, each a stack of its own that a barrier leaves */
static int run_group(unsigned count)
{
   unsigned i, phase, waiting = count;
   for (i = 0; i < count; i++)
   {
      cpu.thread[i] = cpu.main;
      cpu.thread[i].uc_stack.ss_sp   = stacks + i * AIR_CPU_STACK;
      cpu.thread[i].uc_stack.ss_size = AIR_CPU_STACK;
      cpu.thread[i].uc_link          = &cpu.main;
      makecontext(&cpu.thread[i], entry, 0);
   }
   for (phase = 0; waiting; phase++)
   {
      waiting = 0;
      for (i = 0; i < count; i++)
      {
         cpu.now = phase & 1 ? count - 1 - i : i;
         swapcontext(&cpu.main, &cpu.thread[cpu.now]);
         waiting += cpu.waits[cpu.now];
      }
      if (waiting && waiting != count)
         return 0;
   }
   return 1;
}

int air_cpu_dispatch(air_cpu_thread_t thread, void *user, int barriers,
      unsigned x, unsigned y, unsigned z, unsigned tx, unsigned ty)
{
   const unsigned count = tx * ty;
   unsigned g, i;
   if (!count || count > AIR_CPU_THREADS)
      return 0;
   if (!stacks && (!(stacks = (unsigned char*)malloc(AIR_CPU_THREADS * AIR_CPU_STACK)) || getcontext(&cpu.main)))
      return 0;
   cpu.direct = !barriers;
   cpu.run  = thread;
   cpu.user = user;
   memset(cpu.at, 0, sizeof(cpu.at));
   for (g = 0; g < x * y * z; g++)
   {
      for (i = 0; i < count; i++)
      {
         air_cpu_at_t *at = &cpu.at[i];
         at->group[0]  = g % x;
         at->group[1]  = g / x % y;
         at->group[2]  = g / x / y;
         at->thread[0] = at->group[0] * tx + i % tx;
         at->thread[1] = at->group[1] * ty + i / tx;
         at->thread[2] = at->group[2];
         at->index     = i;
      }
      if (!barriers)
         for (i = 0; i < count; i++)
            thread(user, &cpu.at[i]);
      else if (!run_group(count))
         return 0;
   }
   return 1;
}

/* ---- Metal's functions ---- */

#define AIR(name) __asm__("air." name)
#define EACH(n, e) do { int i_; for (i_ = 0; i_ < (n); i_++) r[i_] = (e); } while (0)
#define I i_

static float lesser(float a, float b)  { return b < a ? b : a; }
static float greater(float a, float b) { return b > a ? b : a; }
static float held(float v, float a, float b) { return lesser(greater(v, a), b); }

uint32_t   air_min_u(uint32_t a, uint32_t b) AIR("min.u.i32");
uint32_t   air_min_u(uint32_t a, uint32_t b) { return a < b ? a : b; }
uint32_t   air_max_u(uint32_t a, uint32_t b) AIR("max.u.i32");
uint32_t   air_max_u(uint32_t a, uint32_t b) { return a > b ? a : b; }
air_uint2  air_min_u2(air_uint2 a, air_uint2 b) AIR("min.u.v2i32");
air_uint2  air_min_u2(air_uint2 a, air_uint2 b) { air_uint2 r; EACH(2, air_min_u(a[I], b[I])); return r; }
int32_t    air_clamp_s(int32_t v, int32_t a, int32_t b) AIR("clamp.s.i32");
int32_t    air_clamp_s(int32_t v, int32_t a, int32_t b) { return v < a ? a : v > b ? b : v; }
air_uint2  air_clamp_s2(air_uint2 v, air_uint2 a, air_uint2 b) AIR("clamp.s.v2i32");
air_uint2  air_clamp_s2(air_uint2 v, air_uint2 a, air_uint2 b)
{ air_uint2 r; EACH(2, (uint32_t)air_clamp_s((int32_t)v[I], (int32_t)a[I], (int32_t)b[I])); return r; }
uint32_t   air_popcount(uint32_t v) AIR("popcount.i32");
uint32_t   air_popcount(uint32_t v) { return (uint32_t)__builtin_popcount(v); }
uint32_t   air_clz(uint32_t v, char undefined) AIR("clz.i32");
uint32_t   air_clz(uint32_t v, char undefined) { (void)undefined; return v ? (uint32_t)__builtin_clz(v) : 32; }
uint32_t   air_or(uint32_t *p, uint32_t v, int order, int scope, char is_volatile) AIR("atomic.global.or.u.i32");
uint32_t   air_or(uint32_t *p, uint32_t v, int order, int scope, char is_volatile)
{
   const uint32_t was = *p;
   (void)order; (void)scope; (void)is_volatile;
   *p = was | v;
   return was;
}

/* (a conversion of what does not fit is held to what does, as Apple's is) */
float      air_f_u(uint32_t v) AIR("convert.f.f32.u.i32");
float      air_f_u(uint32_t v) { return (float)v; }
uint32_t   air_u_f(float v) AIR("convert.u.i32.f.f32");
uint32_t   air_u_f(float v) { return v > 0.f ? v < 4294967296.f ? (uint32_t)v : 0xffffffffu : 0; }
air_float2 air_f_u2(air_uint2 v) AIR("convert.f.v2f32.u.v2i32");
air_float2 air_f_u2(air_uint2 v) { air_float2 r; EACH(2, (float)v[I]); return r; }
air_uint2  air_s_f2(air_float2 v) AIR("convert.s.v2i32.f.v2f32");
air_uint2  air_s_f2(air_float2 v) { air_uint2 r; EACH(2, (uint32_t)(int32_t)v[I]); return r; }

float      air_fabs1(float v) AIR("fast_fabs.f32");
float      air_fabs1(float v) { return fabsf(v); }
float      air_floor1(float v) AIR("fast_floor.f32");
float      air_floor1(float v) { return floorf(v); }
air_float2 air_floor2(air_float2 v) AIR("fast_floor.v2f32");
air_float2 air_floor2(air_float2 v) { air_float2 r; EACH(2, floorf(v[I])); return r; }
air_float2 air_fract2(air_float2 v) AIR("fast_fract.v2f32");
air_float2 air_fract2(air_float2 v) { air_float2 r; EACH(2, v[I] - floorf(v[I])); return r; }
float      air_round1(float v) AIR("fast_round.f32");
float      air_round1(float v) { return roundf(v); }
air_float2 air_round2(air_float2 v) AIR("fast_round.v2f32");
air_float2 air_round2(air_float2 v) { air_float2 r; EACH(2, roundf(v[I])); return r; }
float      air_fmax1(float a, float b) AIR("fast_fmax.f32");
float      air_fmax1(float a, float b) { return greater(a, b); }
float      air_mix1(float a, float b, float t) AIR("mix.f32");
float      air_mix1(float a, float b, float t) { return a + (b - a) * t; }
float      air_clamp1(float v, float a, float b) AIR("fast_clamp.f32");
float      air_clamp1(float v, float a, float b) { return held(v, a, b); }
air_float2 air_clamp2(air_float2 v, air_float2 a, air_float2 b) AIR("fast_clamp.v2f32");
air_float2 air_clamp2(air_float2 v, air_float2 a, air_float2 b) { air_float2 r; EACH(2, held(v[I], a[I], b[I])); return r; }
air_float4 air_clamp3(air_float4 v, air_float4 a, air_float4 b) AIR("fast_clamp.v3f32");
air_float4 air_clamp3(air_float4 v, air_float4 a, air_float4 b)
{ air_float4 r = { 0.f, 0.f, 0.f, 0.f }; EACH(3, held(v[I], a[I], b[I])); return r; }
float      air_dot3(air_float4 a, air_float4 b) AIR("dot.v3f32");
float      air_dot3(air_float4 a, air_float4 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
float      air_powr1(float a, float b) AIR("fast_powr.f32");
float      air_powr1(float a, float b) { return powf(a, b); }
air_float4 air_powr3(air_float4 a, air_float4 b) AIR("fast_powr.v3f32");
air_float4 air_powr3(air_float4 a, air_float4 b)
{ air_float4 r = { 0.f, 0.f, 0.f, 0.f }; EACH(3, powf(a[I], b[I])); return r; }

uint32_t   air_width(const air_cpu_texture_t *t, uint32_t level) AIR("get_width_texture_2d");
uint32_t   air_width(const air_cpu_texture_t *t, uint32_t level) { (void)level; return t->width; }
uint32_t   air_height(const air_cpu_texture_t *t, uint32_t level) AIR("get_height_texture_2d");
uint32_t   air_height(const air_cpu_texture_t *t, uint32_t level) { (void)level; return t->height; }
air_float4 air_read(const air_cpu_texture_t *t, air_uint2 at, uint32_t level, uint32_t access) AIR("read_texture_2d.v4f32");
air_float4 air_read(const air_cpu_texture_t *t, air_uint2 at, uint32_t level, uint32_t access)
{
   air_float4 r = { 0.f, 0.f, 0.f, 0.f };
   (void)level; (void)access;
   if (at[0] < t->width && at[1] < t->height)
      memcpy(&r, t->texels + ((size_t)at[1] * t->width + at[0]) * 4, sizeof(r));
   return r;
}
void       air_write(air_cpu_texture_t *t, air_uint2 at, air_float4 v, uint32_t level, uint32_t access) AIR("write_texture_2d.v4f32");
void       air_write(air_cpu_texture_t *t, air_uint2 at, air_float4 v, uint32_t level, uint32_t access)
{
   (void)level; (void)access;
   if (at[0] < t->width && at[1] < t->height)
      memcpy(t->texels + ((size_t)at[1] * t->width + at[0]) * 4, &v, sizeof(v));
   else
      t->outside++;
}
