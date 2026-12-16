/*
  libco.ppc64v2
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

static thread_local uint64_t co_active_buffer[96] __attribute__((aligned(16)));
static thread_local cothread_t co_active_handle;

__asm__ (
      ".pushsection .text\n"
      ".align 4\n"
      ".globl co_switch_ppc64v2\n"
      ".type co_switch_ppc64v2, @function\n"
      "co_switch_ppc64v2:\n"
      ".localentry co_switch_ppc64v2, 0\n"
      "  std 1, 0(4)\n"
      "  std 2, 8(4)\n"
      "  std 14, 16(4)\n"
      "  std 15, 24(4)\n"
      "  std 16, 32(4)\n"
      "  std 17, 40(4)\n"
      "  std 18, 48(4)\n"
      "  std 19, 56(4)\n"
      "  std 20, 64(4)\n"
      "  std 21, 72(4)\n"
      "  std 22, 80(4)\n"
      "  std 23, 88(4)\n"
      "  std 24, 96(4)\n"
      "  std 25, 104(4)\n"
      "  std 26, 112(4)\n"
      "  std 27, 120(4)\n"
      "  std 28, 128(4)\n"
      "  std 29, 136(4)\n"
      "  std 30, 144(4)\n"
      "  std 31, 152(4)\n"
      "  mflr 0\n"
      "  std 0, 160(4)\n"
      "  mfcr 0\n"
      "  std 0, 168(4)\n"
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
      "  mffs 0\n"
      "  stfd 0, 184(4)\n"
      "  stfd 14, 192(4)\n"
      "  stfd 15, 200(4)\n"
      "  stfd 16, 208(4)\n"
      "  stfd 17, 216(4)\n"
      "  stfd 18, 224(4)\n"
      "  stfd 19, 232(4)\n"
      "  stfd 20, 240(4)\n"
      "  stfd 21, 248(4)\n"
      "  stfd 22, 256(4)\n"
      "  stfd 23, 264(4)\n"
      "  stfd 24, 272(4)\n"
      "  stfd 25, 280(4)\n"
      "  stfd 26, 288(4)\n"
      "  stfd 27, 296(4)\n"
      "  stfd 28, 304(4)\n"
      "  stfd 29, 312(4)\n"
      "  stfd 30, 320(4)\n"
      "  stfd 31, 328(4)\n"
#endif
#if defined(__ALTIVEC__) || defined(__VSX__)
      "  mfvscr 0\n"
      "  li 5, 528\n"
      "  stvx 0, 4, 5\n"
      "  li 5, 336\n"
      "  stvx 20, 4, 5\n"
      "  li 5, 352\n"
      "  stvx 21, 4, 5\n"
      "  li 5, 368\n"
      "  stvx 22, 4, 5\n"
      "  li 5, 384\n"
      "  stvx 23, 4, 5\n"
      "  li 5, 400\n"
      "  stvx 24, 4, 5\n"
      "  li 5, 416\n"
      "  stvx 25, 4, 5\n"
      "  li 5, 432\n"
      "  stvx 26, 4, 5\n"
      "  li 5, 448\n"
      "  stvx 27, 4, 5\n"
      "  li 5, 464\n"
      "  stvx 28, 4, 5\n"
      "  li 5, 480\n"
      "  stvx 29, 4, 5\n"
      "  li 5, 496\n"
      "  stvx 30, 4, 5\n"
      "  li 5, 512\n"
      "  stvx 31, 4, 5\n"
#endif
      "  ld 1, 0(3)\n"
      "  ld 2, 8(3)\n"
      "  ld 14, 16(3)\n"
      "  ld 15, 24(3)\n"
      "  ld 16, 32(3)\n"
      "  ld 17, 40(3)\n"
      "  ld 18, 48(3)\n"
      "  ld 19, 56(3)\n"
      "  ld 20, 64(3)\n"
      "  ld 21, 72(3)\n"
      "  ld 22, 80(3)\n"
      "  ld 23, 88(3)\n"
      "  ld 24, 96(3)\n"
      "  ld 25, 104(3)\n"
      "  ld 26, 112(3)\n"
      "  ld 27, 120(3)\n"
      "  ld 28, 128(3)\n"
      "  ld 29, 136(3)\n"
      "  ld 30, 144(3)\n"
      "  ld 31, 152(3)\n"
      "  ld 0, 168(3)\n"
      "  mtcr 0\n"
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
      "  lfd 0, 184(3)\n"
      "  mtfsf 0xff, 0, 1, 0\n"
      "  lfd 14, 192(3)\n"
      "  lfd 15, 200(3)\n"
      "  lfd 16, 208(3)\n"
      "  lfd 17, 216(3)\n"
      "  lfd 18, 224(3)\n"
      "  lfd 19, 232(3)\n"
      "  lfd 20, 240(3)\n"
      "  lfd 21, 248(3)\n"
      "  lfd 22, 256(3)\n"
      "  lfd 23, 264(3)\n"
      "  lfd 24, 272(3)\n"
      "  lfd 25, 280(3)\n"
      "  lfd 26, 288(3)\n"
      "  lfd 27, 296(3)\n"
      "  lfd 28, 304(3)\n"
      "  lfd 29, 312(3)\n"
      "  lfd 30, 320(3)\n"
      "  lfd 31, 328(3)\n"
#endif
#if defined(__ALTIVEC__) || defined(__VSX__)
      "  li 5, 528\n"
      "  lvx 0, 3, 5\n"
      "  mtvscr 0\n"
      "  li 5, 336\n"
      "  lvx 20, 3, 5\n"
      "  li 5, 352\n"
      "  lvx 21, 3, 5\n"
      "  li 5, 368\n"
      "  lvx 22, 3, 5\n"
      "  li 5, 384\n"
      "  lvx 23, 3, 5\n"
      "  li 5, 400\n"
      "  lvx 24, 3, 5\n"
      "  li 5, 416\n"
      "  lvx 25, 3, 5\n"
      "  li 5, 432\n"
      "  lvx 26, 3, 5\n"
      "  li 5, 448\n"
      "  lvx 27, 3, 5\n"
      "  li 5, 464\n"
      "  lvx 28, 3, 5\n"
      "  li 5, 480\n"
      "  lvx 29, 3, 5\n"
      "  li 5, 496\n"
      "  lvx 30, 3, 5\n"
      "  li 5, 512\n"
      "  lvx 31, 3, 5\n"
#endif
      "  ld 12, 160(3)\n"
      "  mtctr 12\n"
      "  bctr\n"
      ".size co_switch_ppc64v2, .-co_switch_ppc64v2\n"
      ".popsection\n"
    );

/* ASM */
void co_switch_ppc64v2(cothread_t handle, cothread_t current);

static void co_entry(void)
{
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)
         ((uint64_t*)co_active_handle)[22];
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
   uint64_t toc;
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
   double fpscr;
#endif

   memset(ptr, 0, 68 * sizeof(*ptr));

   sp = (uintptr_t)ptr + total - 32;
   memset((void*)sp, 0, 32);

   __asm__ __volatile__("mr %0, 2" : "=r"(toc));

   ptr[0]  = (uint64_t)sp;
   ptr[1]  = toc;
   ptr[20] = (uint64_t)(uintptr_t)co_entry;
   ptr[22] = (uint64_t)(uintptr_t)entrypoint;
#if defined(__ALTIVEC__) || defined(__VSX__)
   __asm__ __volatile__("mfvscr 0\n\tstvx 0, 0, %0"
         : : "r"(&ptr[66]) : "v0", "memory");
#endif
#if !defined(_SOFT_FLOAT) && !defined(__NO_FPRS__)
   __asm__ __volatile__("mffs %0" : "=f"(fpscr));
   memcpy(&ptr[23], &fpscr, sizeof(fpscr));
#endif

   return handle;
}

cothread_t co_create(unsigned int size, void (*entrypoint)(void))
{
   cothread_t handle = NULL;

   if (size > UINT_MAX - 1023U - 1024U)
      return NULL;
   size              = (size + 1023U) & ~1023U;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || (HAVE_POSIX_MEMALIGN >= 1)
   if (posix_memalign(&handle, 1024, (size_t)size + 1024) != 0)
      return NULL;
#else
   handle = memalign(1024, (size_t)size + 1024);
#endif

   if (!handle)
      return NULL;
   return co_lay_out(handle, (size_t)size + 1024, entrypoint);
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
   co_switch_ppc64v2(co_active_handle = handle, co_previous_handle);
}

#ifdef __cplusplus
}
#endif
