#ifndef LIBRETRO_AUDIO_CONVERSION_SIMD_H
#define LIBRETRO_AUDIO_CONVERSION_SIMD_H

#if defined(__GNUC__) && !defined(__clang__) && \
      ((defined(__ALTIVEC__) && !defined(__powerpc64__)) || \
       (defined(__arm__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))))
/* Keep GCC from reintroducing optional SIMD in the scalar fallback
 * or in setup code that runs before dispatch. */
#define AUDIO_SIMD_BASE __attribute__((optimize("no-tree-vectorize")))
#else
#define AUDIO_SIMD_BASE
#endif

/* ARMv7 GCC can build the optional NEON routines alongside a VFP
 * baseline. The caller must test RETRO_SIMD_NEON before entering. */
#if defined(__arm__) && defined(__GNUC__) && !defined(__clang__) && \
      __GNUC__ >= 6 && !defined(__ARM_NEON) && !defined(__ARM_NEON__) && \
      (defined(HAVE_NEON) || (defined(__linux__) && defined(__ARM_FP) && \
       defined(__ARM_ARCH_7A__)))
#define AUDIO_NEON_TARGET __attribute__((target("fpu=neon")))
#define AUDIO_HAVE_NEON
#else
#define AUDIO_NEON_TARGET
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#define AUDIO_HAVE_NEON
#endif
#endif

#endif
