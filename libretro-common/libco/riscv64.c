/*
  libco.riscv64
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
      ".globl co_switch_riscv64\n"
      ".type co_switch_riscv64, @function\n"
      "co_switch_riscv64:\n"
      "  sd ra, 0(a1)\n"
      "  sd sp, 8(a1)\n"
      "  sd s0, 16(a1)\n"
      "  sd s1, 24(a1)\n"
      "  sd s2, 32(a1)\n"
      "  sd s3, 40(a1)\n"
      "  sd s4, 48(a1)\n"
      "  sd s5, 56(a1)\n"
      "  sd s6, 64(a1)\n"
      "  sd s7, 72(a1)\n"
      "  sd s8, 80(a1)\n"
      "  sd s9, 88(a1)\n"
      "  sd s10, 96(a1)\n"
      "  sd s11, 104(a1)\n"
#if defined(__riscv_flen) && __riscv_flen == 64
      "  fsd fs0, 112(a1)\n"
      "  fsd fs1, 120(a1)\n"
      "  fsd fs2, 128(a1)\n"
      "  fsd fs3, 136(a1)\n"
      "  fsd fs4, 144(a1)\n"
      "  fsd fs5, 152(a1)\n"
      "  fsd fs6, 160(a1)\n"
      "  fsd fs7, 168(a1)\n"
      "  fsd fs8, 176(a1)\n"
      "  fsd fs9, 184(a1)\n"
      "  fsd fs10, 192(a1)\n"
      "  fsd fs11, 200(a1)\n"
      "  frcsr t0\n"
      "  sw t0, 208(a1)\n"
#elif defined(__riscv_flen) && __riscv_flen == 32
      "  fsw fs0, 112(a1)\n"
      "  fsw fs1, 116(a1)\n"
      "  fsw fs2, 120(a1)\n"
      "  fsw fs3, 124(a1)\n"
      "  fsw fs4, 128(a1)\n"
      "  fsw fs5, 132(a1)\n"
      "  fsw fs6, 136(a1)\n"
      "  fsw fs7, 140(a1)\n"
      "  fsw fs8, 144(a1)\n"
      "  fsw fs9, 148(a1)\n"
      "  fsw fs10, 152(a1)\n"
      "  fsw fs11, 156(a1)\n"
      "  frcsr t0\n"
      "  sw t0, 160(a1)\n"
#endif
      "  ld sp, 8(a0)\n"
      "  ld s0, 16(a0)\n"
      "  ld s1, 24(a0)\n"
      "  ld s2, 32(a0)\n"
      "  ld s3, 40(a0)\n"
      "  ld s4, 48(a0)\n"
      "  ld s5, 56(a0)\n"
      "  ld s6, 64(a0)\n"
      "  ld s7, 72(a0)\n"
      "  ld s8, 80(a0)\n"
      "  ld s9, 88(a0)\n"
      "  ld s10, 96(a0)\n"
      "  ld s11, 104(a0)\n"
#if defined(__riscv_flen) && __riscv_flen == 64
      "  fld fs0, 112(a0)\n"
      "  fld fs1, 120(a0)\n"
      "  fld fs2, 128(a0)\n"
      "  fld fs3, 136(a0)\n"
      "  fld fs4, 144(a0)\n"
      "  fld fs5, 152(a0)\n"
      "  fld fs6, 160(a0)\n"
      "  fld fs7, 168(a0)\n"
      "  fld fs8, 176(a0)\n"
      "  fld fs9, 184(a0)\n"
      "  fld fs10, 192(a0)\n"
      "  fld fs11, 200(a0)\n"
      "  lw t0, 208(a0)\n"
      "  fscsr t0\n"
#elif defined(__riscv_flen) && __riscv_flen == 32
      "  flw fs0, 112(a0)\n"
      "  flw fs1, 116(a0)\n"
      "  flw fs2, 120(a0)\n"
      "  flw fs3, 124(a0)\n"
      "  flw fs4, 128(a0)\n"
      "  flw fs5, 132(a0)\n"
      "  flw fs6, 136(a0)\n"
      "  flw fs7, 140(a0)\n"
      "  flw fs8, 144(a0)\n"
      "  flw fs9, 148(a0)\n"
      "  flw fs10, 152(a0)\n"
      "  flw fs11, 156(a0)\n"
      "  lw t0, 160(a0)\n"
      "  fscsr t0\n"
#endif
      "  ld t1, 0(a0)\n"
      "  jr t1\n"
      ".size co_switch_riscv64, .-co_switch_riscv64\n"
      ".popsection\n"
    );

/* ASM */
void co_switch_riscv64(cothread_t handle, cothread_t current);

static void co_entry(void)
{
   uint64_t *ptr = (uint64_t*)co_active_handle;
#if defined(__riscv_flen) && __riscv_flen == 64
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[27];
#elif defined(__riscv_flen) && __riscv_flen == 32
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[21];
#else
   void (*entrypoint)(void) = (void (*)(void))(uintptr_t)ptr[14];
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
#if defined(__riscv_flen) && (__riscv_flen == 64 || __riscv_flen == 32)
   uint32_t fcsr;
#endif

#if defined(__riscv_flen) && __riscv_flen == 64
   memset(ptr, 0, 28 * sizeof(*ptr));
   __asm__ __volatile__("frcsr %0" : "=r"(fcsr));
   memcpy(&ptr[26], &fcsr, sizeof(fcsr));
   ptr[27] = (uint64_t)(uintptr_t)entrypoint;
#elif defined(__riscv_flen) && __riscv_flen == 32
   memset(ptr, 0, 22 * sizeof(*ptr));
   __asm__ __volatile__("frcsr %0" : "=r"(fcsr));
   memcpy(&ptr[20], &fcsr, sizeof(fcsr));
   ptr[21] = (uint64_t)(uintptr_t)entrypoint;
#else
   memset(ptr, 0, 15 * sizeof(*ptr));
   ptr[14] = (uint64_t)(uintptr_t)entrypoint;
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
   co_switch_riscv64(co_active_handle = handle, co_previous_handle);
}

#ifdef __cplusplus
}
#endif
