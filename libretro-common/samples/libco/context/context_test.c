/* Exercise ABI registers and independent floating-point modes on both stacks. */
#include <libco.h>
#include <stdint.h>
#include <stdio.h>
#include <limits.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif
#if (defined(__powerpc64__) || defined(_ARCH_PPC64)) && defined(_CALL_ELF) && _CALL_ELF == 2 && (defined(__ALTIVEC__) || defined(__VSX__))
static unsigned vector_control_get(void)
{
   unsigned value[4] __attribute__((aligned(16)));
   __asm__ __volatile__("mfvscr 0\n\tstvx 0, 0, %0"
         : : "r"(value) : "v0", "memory");
   return value[0] | value[1] | value[2] | value[3];
}
static void vector_control_set(unsigned control)
{
   unsigned value[4] __attribute__((aligned(16)));
   value[0] = value[1] = value[2] = value[3] = control;
   __asm__ __volatile__("lvx 0, 0, %0\n\tmtvscr 0"
         : : "r"(value) : "v0", "memory");
}
#define VECTOR_MODE_MASK 0x10000U
#else
#define vector_control_get() 0U
#define vector_control_set(value) ((void)(value))
#define VECTOR_MODE_MASK 0U
#endif
#if defined(__aarch64__)
#define MODE_MASK 0xc00000U
#define CHILD_MODE 0x400000U
#define PARENT_MODE 0x800000U
static unsigned control_get(void)
{
   uint64_t value;
   __asm__ __volatile__("mrs %0, fpcr" : "=r"(value));
   return (unsigned)value;
}
static void control_set(unsigned control)
{
   uint64_t value = control;
   __asm__ __volatile__("msr fpcr, %0" : : "r"(value));
}
#elif defined(__arm__) || defined(__ARM_EABI__)
#if defined(__ARM_FP) || (defined(__VFP_FP__) && !defined(__SOFTFP__))
#define MODE_MASK 0xc00000U
#define CHILD_MODE 0x400000U
#define PARENT_MODE 0x800000U
static unsigned control_get(void)
{
   uint32_t value;
   __asm__ __volatile__("vmrs %0, fpscr" : "=r"(value));
   return (unsigned)value;
}
static void control_set(unsigned control)
{
   uint32_t value = (uint32_t)control;
   __asm__ __volatile__("vmsr fpscr, %0" : : "r"(value));
}
#else
#define MODE_MASK 0U
#define CHILD_MODE 0U
#define PARENT_MODE 0U
static unsigned control_get(void)
{
   return 0U;
}
static void control_set(unsigned control)
{
   (void)control;
}
#endif
#elif (defined(__powerpc64__) || defined(_ARCH_PPC64)) && defined(_CALL_ELF) && _CALL_ELF == 2
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
#define MODE_MASK UINT64_C(0x700000003)
#define CHILD_MODE UINT64_C(0x200000002)
#define PARENT_MODE UINT64_C(0x300000003)
static uint64_t control_get(void)
{
   union
   {
      double d;
      uint64_t u;
   } fpscr;
   __asm__ __volatile__("mffs %0" : "=f"(fpscr.d));
   return fpscr.u;
}
static void control_set(uint64_t control)
{
   union
   {
      double d;
      uint64_t u;
   } fpscr;
   fpscr.u = (uint64_t)control;
   __asm__ __volatile__("mtfsf 0xff, %0, 1, 0" : : "f"(fpscr.d));
}
#else
#define MODE_MASK 0U
#define CHILD_MODE 0U
#define PARENT_MODE 0U
static unsigned control_get(void)
{
   return 0U;
}
static void control_set(unsigned control)
{
   (void)control;
}
#endif
#elif defined(__riscv) && __riscv_xlen == 64
#if defined(__riscv_flen)
#define MODE_MASK 0xe0U
#define CHILD_MODE 0x40U
#define PARENT_MODE 0x60U
static unsigned control_get(void)
{
   uint32_t value;
   __asm__ __volatile__("frcsr %0" : "=r"(value));
   return (unsigned)value;
}
static void control_set(unsigned control)
{
   uint32_t value = (uint32_t)control;
   __asm__ __volatile__("fscsr %0" : : "r"(value));
}
#else
#define MODE_MASK 0U
#define CHILD_MODE 0U
#define PARENT_MODE 0U
static unsigned control_get(void)
{
   return 0U;
}
static void control_set(unsigned control)
{
   (void)control;
}
#endif
#elif defined(__s390x__)
#if !defined(__SOFT_FLOAT)
#define MODE_MASK 0x3U
#define CHILD_MODE 0x2U
#define PARENT_MODE 0x3U
static unsigned control_get(void)
{
   uint32_t value;
   __asm__ __volatile__("stfpc %0" : "=Q"(value));
   return (unsigned)value;
}
static void control_set(unsigned control)
{
   uint32_t value = (uint32_t)control;
   __asm__ __volatile__("lfpc %0" : : "Q"(value));
}
#else
#define MODE_MASK 0U
#define CHILD_MODE 0U
#define PARENT_MODE 0U
static unsigned control_get(void)
{
   return 0U;
}
static void control_set(unsigned control)
{
   (void)control;
}
#endif
#elif defined(__loongarch_lp64)
#if defined(__loongarch_frlen) && __loongarch_frlen > 0
#define MODE_MASK 0x300U
#define CHILD_MODE 0x200U
#define PARENT_MODE 0x300U
static unsigned control_get(void)
{
   uint32_t value;
   __asm__ __volatile__("movfcsr2gr %0, $fcsr0" : "=r"(value));
   return (unsigned)value;
}
static void control_set(unsigned control)
{
   uint32_t value = (uint32_t)control;
   __asm__ __volatile__("movgr2fcsr $fcsr0, %0" : : "r"(value));
}
#else
#define MODE_MASK 0U
#define CHILD_MODE 0U
#define PARENT_MODE 0U
static unsigned control_get(void)
{
   return 0U;
}
static void control_set(unsigned control)
{
   (void)control;
}
#endif
#else
#include <xmmintrin.h>
#define MODE_MASK 0x6000U
#define CHILD_MODE 0x2000U
#define PARENT_MODE 0x4000U
#define control_get() _mm_getcsr()
#define control_set(value) _mm_setcsr(value)
#endif
static cothread_t parent, child;
static unsigned errors, visits;
extern unsigned co_probe(cothread_t handle, uint64_t seed);
static void entry(void)
{
   if ((control_get() & MODE_MASK) != PARENT_MODE)
      ++errors;
   if ((vector_control_get() & VECTOR_MODE_MASK) != VECTOR_MODE_MASK)
      ++errors;
   control_set((control_get() & ~MODE_MASK) | CHILD_MODE);
   vector_control_set(vector_control_get() & ~VECTOR_MODE_MASK);
   for (;;)
   {
      unsigned result;
      if (co_active() != child || (control_get() & MODE_MASK) != CHILD_MODE)
         ++errors;
      if (vector_control_get() & VECTOR_MODE_MASK)
         ++errors;
      ++visits;
      result = co_probe(parent, UINT64_C(0x123456789abcdef0));
      errors += result;
   }
}
int main(void)
{
   uint64_t original = control_get();
   unsigned i;
   unsigned vector_original = vector_control_get();
   cothread_t bad;
   unsigned char *block;
   void *memory;
#ifdef _WIN32
   SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
#endif
   parent = co_active();
   if (!parent)
      return 2;
   control_set((original & ~MODE_MASK) | PARENT_MODE);
   vector_control_set(vector_original | VECTOR_MODE_MASK);
   child = co_create(65536, entry);
   if (!child)
      return 2;
   for (i = 0; i < 1000; ++i)
   {
      unsigned result = co_probe(child, UINT64_C(0xfedcba9876543210));
      errors += result;
      if (co_active() != parent || (control_get() & MODE_MASK) != PARENT_MODE)
         ++errors;
      if ((vector_control_get() & VECTOR_MODE_MASK) != VECTOR_MODE_MASK)
         ++errors;
   }
   co_delete(child);
   /* The same on a block the caller owns, 1024-aligned as co_derive
    * asks: a misaligned or too small one is refused */
   if (!(block = (unsigned char*)malloc(65536 + 2048)))
      return 2;
   memory = block + ((1024U - ((uintptr_t)block & 1023U)) & 1023U);
   if ((bad = co_derive((unsigned char*)memory + 8, 65536, entry)))
      ++errors;
   if ((bad = co_derive(memory, 64, entry)))
      ++errors;
   if (!(child = co_derive(memory, 65536, entry)))
      return 2;
   for (i = 0; i < 1000; ++i)
   {
      unsigned result = co_probe(child, UINT64_C(0xfedcba9876543210));
      errors += result;
      if (co_active() != parent || (control_get() & MODE_MASK) != PARENT_MODE)
         ++errors;
      if ((vector_control_get() & VECTOR_MODE_MASK) != VECTOR_MODE_MASK)
         ++errors;
   }
   free(block);
   control_set(original);
   vector_control_set(vector_original);
   bad = co_create(UINT_MAX, entry);
   if (bad)
   {
      ++errors;
      co_delete(bad);
   }
   bad = co_create(UINT_MAX - 32U, entry);
   if (bad)
   {
      ++errors;
      co_delete(bad);
   }
   if (visits != 2000)
      ++errors;
   printf("libco context state: %u errors\n", errors);
   return errors != 0;
}
