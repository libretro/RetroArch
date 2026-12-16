/*
  libco.loongarch64
  license: public domain
*/

#define LIBCO_C
#include <libco.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#if !defined(__APPLE__) && !defined(__FreeBSD__) && !defined(__NetBSD__) && !defined(__OpenBSD__) && !(HAVE_POSIX_MEMALIGN >= 1)
#include <malloc.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

static thread_local uint64_t co_active_buffer[64];
static thread_local cothread_t co_active_handle;

__asm__ (
      ".pushsection .text\n"
      ".align 2\n"
      ".globl co_switch_loongarch64\n"
      ".type co_switch_loongarch64, @function\n"
      "co_switch_loongarch64:\n"
      "  st.d $ra, $a1, 0\n"
      "  st.d $sp, $a1, 8\n"
      "  st.d $fp, $a1, 16\n"
      "  st.d $s0, $a1, 24\n"
      "  st.d $s1, $a1, 32\n"
      "  st.d $s2, $a1, 40\n"
      "  st.d $s3, $a1, 48\n"
      "  st.d $s4, $a1, 56\n"
      "  st.d $s5, $a1, 64\n"
      "  st.d $s6, $a1, 72\n"
      "  st.d $s7, $a1, 80\n"
      "  st.d $s8, $a1, 88\n"
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
      "  fst.d $fs0, $a1, 96\n"
      "  fst.d $fs1, $a1, 104\n"
      "  fst.d $fs2, $a1, 112\n"
      "  fst.d $fs3, $a1, 120\n"
      "  fst.d $fs4, $a1, 128\n"
      "  fst.d $fs5, $a1, 136\n"
      "  fst.d $fs6, $a1, 144\n"
      "  fst.d $fs7, $a1, 152\n"
      "  movfcsr2gr $t0, $fcsr0\n"
      "  st.w $t0, $a1, 160\n"
#elif defined(__loongarch_frlen) && __loongarch_frlen == 32
      "  fst.s $fs0, $a1, 96\n"
      "  fst.s $fs1, $a1, 100\n"
      "  fst.s $fs2, $a1, 104\n"
      "  fst.s $fs3, $a1, 108\n"
      "  fst.s $fs4, $a1, 112\n"
      "  fst.s $fs5, $a1, 116\n"
      "  fst.s $fs6, $a1, 120\n"
      "  fst.s $fs7, $a1, 124\n"
      "  movfcsr2gr $t0, $fcsr0\n"
      "  st.w $t0, $a1, 128\n"
#endif
      "  ld.d $sp, $a0, 8\n"
      "  ld.d $fp, $a0, 16\n"
      "  ld.d $s0, $a0, 24\n"
      "  ld.d $s1, $a0, 32\n"
      "  ld.d $s2, $a0, 40\n"
      "  ld.d $s3, $a0, 48\n"
      "  ld.d $s4, $a0, 56\n"
      "  ld.d $s5, $a0, 64\n"
      "  ld.d $s6, $a0, 72\n"
      "  ld.d $s7, $a0, 80\n"
      "  ld.d $s8, $a0, 88\n"
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
      "  fld.d $fs0, $a0, 96\n"
      "  fld.d $fs1, $a0, 104\n"
      "  fld.d $fs2, $a0, 112\n"
      "  fld.d $fs3, $a0, 120\n"
      "  fld.d $fs4, $a0, 128\n"
      "  fld.d $fs5, $a0, 136\n"
      "  fld.d $fs6, $a0, 144\n"
      "  fld.d $fs7, $a0, 152\n"
      "  ld.w $t0, $a0, 160\n"
      "  movgr2fcsr $fcsr0, $t0\n"
#elif defined(__loongarch_frlen) && __loongarch_frlen == 32
      "  fld.s $fs0, $a0, 96\n"
      "  fld.s $fs1, $a0, 100\n"
      "  fld.s $fs2, $a0, 104\n"
      "  fld.s $fs3, $a0, 108\n"
      "  fld.s $fs4, $a0, 112\n"
      "  fld.s $fs5, $a0, 116\n"
      "  fld.s $fs6, $a0, 120\n"
      "  fld.s $fs7, $a0, 124\n"
      "  ld.w $t0, $a0, 128\n"
      "  movgr2fcsr $fcsr0, $t0\n"
#endif
      "  ld.d $t1, $a0, 0\n"
      "  jr $t1\n"
      ".size co_switch_loongarch64, .-co_switch_loongarch64\n"
      ".popsection\n"
    );

/* ASM */
void co_switch_loongarch64(cothread_t handle, cothread_t current);

static void co_entry(void)
{
   uint64_t *ptr = (uint64_t*)co_active_handle;
#if defined(__loongarch_frlen) && __loongarch_frlen == 64
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[21];
#elif defined(__loongarch_frlen) && __loongarch_frlen == 32
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[17];
#else
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[12];
#endif
   entrypoint();
   abort();
}

/* A block of total bytes, 1024-byte aligned: the context at its base,
 * the stack down from its top */
static cothread_t co_lay_out(cothread_t handle, size_t total,
      void (*entrypoint)(void))
{
   uint64_t *ptr = (uint64_t*)handle;
#if defined(__loongarch_frlen) && (__loongarch_frlen == 64 || __loongarch_frlen == 32)
   uint32_t fcsr;
#endif

#if defined(__loongarch_frlen) && __loongarch_frlen == 64
   memset(ptr, 0, 22 * sizeof(*ptr));
   __asm__ __volatile__("movfcsr2gr %0, $fcsr0" : "=r"(fcsr));
   memcpy(&ptr[20], &fcsr, sizeof(fcsr));
   ptr[21] = (uint64_t)(uintptr_t)entrypoint;
#elif defined(__loongarch_frlen) && __loongarch_frlen == 32
   memset(ptr, 0, 18 * sizeof(*ptr));
   __asm__ __volatile__("movfcsr2gr %0, $fcsr0" : "=r"(fcsr));
   memcpy(&ptr[16], &fcsr, sizeof(fcsr));
   ptr[17] = (uint64_t)(uintptr_t)entrypoint;
#else
   memset(ptr, 0, 13 * sizeof(*ptr));
   ptr[12] = (uint64_t)(uintptr_t)entrypoint;
#endif

   ptr[0] = (uint64_t)(uintptr_t)co_entry;
   ptr[1] = (uint64_t)((uintptr_t)ptr + total - 16);

   return handle;
}

cothread_t co_create(unsigned int size, void (*entrypoint)(void))
{
   cothread_t handle = NULL;

   if (size > UINT_MAX - 1023U - 512U)
      return NULL;
   size              = (size + 1023U) & ~1023U;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || (HAVE_POSIX_MEMALIGN >= 1)
   if (posix_memalign(&handle, 1024, (size_t)size + 512) != 0)
      return NULL;
#else
   handle = memalign(1024, (size_t)size + 512);
#endif

   if (!handle)
      return NULL;
   return co_lay_out(handle, (size_t)size + 512, entrypoint);
}

cothread_t co_derive(void *memory, unsigned int size,
      void (*entrypoint)(void))
{
   if (     !memory || ((uintptr_t)memory & 1023U)
         || size < 1024U + 1024U)
      return NULL;
   return co_lay_out((cothread_t)memory, (size_t)(size & ~1023U),
         entrypoint);
}

cothread_t co_active(void)
{
   if (!co_active_handle)
      co_active_handle = co_active_buffer;
   return co_active_handle;
}

void co_delete(cothread_t handle)
{
   free(handle);
}

void co_switch(cothread_t handle)
{
   cothread_t co_previous_handle = co_active();
   co_switch_loongarch64(co_active_handle = handle, co_previous_handle);
}

#ifdef __cplusplus
}
#endif
