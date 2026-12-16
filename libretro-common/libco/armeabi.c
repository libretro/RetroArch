/*
  libco.armeabi (2013-04-05)
  author: Themaister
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

#if defined(__ARM_FP) || (defined(__VFP_FP__) && !defined(__SOFTFP__))
#define LIBCO_ARM_VFP 1
#if defined(__ARM_FP) && !(__ARM_FP & 8)
#define LIBCO_ARM_VFP_REGS "{s16-s31}"
#else
#define LIBCO_ARM_VFP_REGS "{d8-d15}"
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

static thread_local uint64_t co_active_buffer[32];
static thread_local cothread_t co_active_handle;

__asm__ (
#ifdef __ELF__
      ".pushsection .text\n"
#else
      ".text\n"
#endif
      ".align 2\n"
      ".globl co_switch_arm\n"
      ".globl _co_switch_arm\n"
#ifdef __ELF__
      ".type co_switch_arm, %function\n"
      ".type _co_switch_arm, %function\n"
#endif
#if defined(__thumb2__)
      ".thumb\n"
      ".thumb_func\n"
#else
      ".arm\n"
#endif
      "co_switch_arm:\n"
#if defined(__thumb2__)
      ".thumb_func\n"
#endif
      "_co_switch_arm:\n"
      "  stmia r1!, {r4-r11}\n"
      "  mov r3, sp\n"
      "  stmia r1!, {r3, lr}\n"
#ifdef LIBCO_ARM_VFP
      "  vstmia r1!, " LIBCO_ARM_VFP_REGS "\n"
      "  vmrs r2, fpscr\n"
      "  str r2, [r1]\n"
#endif
      "  ldmia r0!, {r4-r11}\n"
      "  ldmia r0!, {r2, r3}\n"
      "  mov sp, r2\n"
#ifdef LIBCO_ARM_VFP
      "  vldmia r0!, " LIBCO_ARM_VFP_REGS "\n"
      "  ldr r2, [r0]\n"
      "  vmsr fpscr, r2\n"
#endif
      "  bx r3\n"
#ifdef __ELF__
      ".size co_switch_arm, .-co_switch_arm\n"
      ".popsection\n"
#endif
    );

/* ASM */
void co_switch_arm(cothread_t handle, cothread_t current);

static void co_entry(void)
{
   uint32_t *ptr = (uint32_t*)co_active_handle;
#ifdef LIBCO_ARM_VFP
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[27];
#else
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[10];
#endif
   entrypoint();
   abort();
}

/* A block of total bytes, 1024-byte aligned: the context at its base,
 * the stack down from its top */
static cothread_t co_lay_out(cothread_t handle, size_t total,
      void (*entrypoint)(void))
{
   uint32_t *ptr = (uint32_t*)handle;
#ifdef LIBCO_ARM_VFP
   uint32_t fpscr;
   memset(ptr, 0, 28 * sizeof(*ptr));
   __asm__ __volatile__("vmrs %0, fpscr" : "=r"(fpscr));
   ptr[26] = fpscr;
   ptr[27] = (uint32_t)(uintptr_t)entrypoint;
#else
   memset(ptr, 0, 11 * sizeof(*ptr));
   ptr[10] = (uint32_t)(uintptr_t)entrypoint;
#endif
   ptr[8] = (uint32_t)((uintptr_t)ptr + total - 16);
   ptr[9] = (uint32_t)(uintptr_t)co_entry;
   return handle;
}

cothread_t co_create(unsigned int size, void (*entrypoint)(void))
{
   cothread_t handle = NULL;
   if (size > UINT_MAX - 1023U - 256U)
      return NULL;
   size              = (size + 1023U) & ~1023U;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || (HAVE_POSIX_MEMALIGN >= 1)
   if (posix_memalign(&handle, 1024, (size_t)size + 256) != 0)
      return NULL;
#else
   handle = memalign(1024, (size_t)size + 256);
#endif

   if (!handle)
      return NULL;
   return co_lay_out(handle, (size_t)size + 256, entrypoint);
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
   co_switch_arm(co_active_handle = handle, co_previous_handle);
}

#ifdef __cplusplus
}
#endif

#ifdef LIBCO_ARM_VFP
#undef LIBCO_ARM_VFP
#undef LIBCO_ARM_VFP_REGS
#endif
