/*
  libco.s390x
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
      ".align 8\n"
      ".globl co_switch_s390x\n"
      ".type co_switch_s390x, @function\n"
      "co_switch_s390x:\n"
      "  stmg %r6, %r15, 0(%r3)\n"
#if !defined(__SOFT_FLOAT)
      "  std %f8, 80(%r3)\n"
      "  std %f9, 88(%r3)\n"
      "  std %f10, 96(%r3)\n"
      "  std %f11, 104(%r3)\n"
      "  std %f12, 112(%r3)\n"
      "  std %f13, 120(%r3)\n"
      "  std %f14, 128(%r3)\n"
      "  std %f15, 136(%r3)\n"
      "  stfpc 144(%r3)\n"
      "  ld %f8, 80(%r2)\n"
      "  ld %f9, 88(%r2)\n"
      "  ld %f10, 96(%r2)\n"
      "  ld %f11, 104(%r2)\n"
      "  ld %f12, 112(%r2)\n"
      "  ld %f13, 120(%r2)\n"
      "  ld %f14, 128(%r2)\n"
      "  ld %f15, 136(%r2)\n"
      "  lfpc 144(%r2)\n"
#endif
      "  lmg %r6, %r15, 0(%r2)\n"
      "  br %r14\n"
      ".size co_switch_s390x, .-co_switch_s390x\n"
      ".popsection\n"
    );

/* ASM */
void co_switch_s390x(cothread_t handle, cothread_t current);

static void co_entry(void)
{
   uint64_t *ptr = (uint64_t*)co_active_handle;
#if !defined(__SOFT_FLOAT)
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[19];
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
   uint64_t *ptr = (uint64_t*)handle;
   uintptr_t sp;
#if !defined(__SOFT_FLOAT)
   uint32_t fpc;
#endif

#if !defined(__SOFT_FLOAT)
   memset(ptr, 0, 20 * sizeof(*ptr));
   __asm__ __volatile__("stfpc %0" : "=Q"(fpc));
   memcpy((char*)ptr + 144, &fpc, sizeof(fpc));
   ptr[19] = (uint64_t)(uintptr_t)entrypoint;
#else
   memset(ptr, 0, 11 * sizeof(*ptr));
   ptr[10] = (uint64_t)(uintptr_t)entrypoint;
#endif

   sp     = (uintptr_t)ptr + total - 160;
   memset((void*)sp, 0, 160);
   ptr[8] = (uint64_t)(uintptr_t)co_entry;
   ptr[9] = (uint64_t)sp;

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
   co_switch_s390x(co_active_handle = handle, co_previous_handle);
}

#ifdef __cplusplus
}
#endif
