/* Exercise ABI registers and independent floating-point modes on both stacks. */
#include <libco.h>
#include <stdint.h>
#include <stdio.h>
#include <limits.h>
#ifdef _WIN32
#include <windows.h>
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
#define MODE_MASK 0x3U
#define CHILD_MODE 0x2U
#define PARENT_MODE 0x3U
static unsigned control_get(void)
{
   union
   {
      double d;
      uint64_t u;
   } fpscr;
   __asm__ __volatile__("mffs %0" : "=f"(fpscr.d));
   return (unsigned)(fpscr.u & UINT64_C(0xffffffff));
}
static void control_set(unsigned control)
{
   union
   {
      double d;
      uint64_t u;
   } fpscr;
   fpscr.u = (uint64_t)control;
   __asm__ __volatile__("mtfsf 0xff, %0" : : "f"(fpscr.d));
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
   control_set((control_get() & ~MODE_MASK) | CHILD_MODE);
   for (;;)
   {
      unsigned result;
      if (co_active() != child || (control_get() & MODE_MASK) != CHILD_MODE)
         ++errors;
      ++visits;
      result = co_probe(parent, UINT64_C(0x123456789abcdef0));
      errors += result;
   }
}
int main(void)
{
   unsigned i, original = control_get();
   cothread_t bad;
#ifdef _WIN32
   SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
#endif
   parent = co_active();
   if (!parent)
      return 2;
   control_set((original & ~MODE_MASK) | PARENT_MODE);
   child = co_create(65536, entry);
   if (!child)
      return 2;
   for (i = 0; i < 1000; ++i)
   {
      unsigned result = co_probe(child, UINT64_C(0xfedcba9876543210));
      errors += result;
      if (co_active() != parent || (control_get() & MODE_MASK) != PARENT_MODE)
         ++errors;
   }
   co_delete(child);
   control_set(original);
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
   if (visits != 1000)
      ++errors;
   printf("libco context state: %u errors\n", errors);
   return errors != 0;
}
