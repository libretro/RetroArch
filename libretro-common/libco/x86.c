/*
  libco.x86 (2009-10-12)
  author: byuu
  license: public domain
*/

#define LIBCO_C
#include <libco.h>
#include <assert.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_MSC_VER)
  #define fastcall __fastcall
#elif defined(__GNUC__)
  #define fastcall __attribute__((fastcall))
#else
  #error "libco: please define fastcall macro"
#endif

static thread_local long co_active_buffer[64];
static thread_local cothread_t co_active_handle = 0;
static void (fastcall *co_swap)(cothread_t, cothread_t) = 0;

/* ABI: fastcall */
static unsigned char co_swap_function[] = {
#ifdef _WIN32
  /* the thread's SEH chain head, stack base and limit and deallocation
   * stack are each cothread's own */
  0x64, 0xa1, 0x00, 0x00, 0x00, 0x00, /* mov eax,fs:[0x000]  */
  0x89, 0x42, 0x14,                   /* mov [edx+0x14],eax  */
  0x64, 0xa1, 0x04, 0x00, 0x00, 0x00, /* mov eax,fs:[0x004]  */
  0x89, 0x42, 0x18,                   /* mov [edx+0x18],eax  */
  0x64, 0xa1, 0x08, 0x00, 0x00, 0x00, /* mov eax,fs:[0x008]  */
  0x89, 0x42, 0x1c,                   /* mov [edx+0x1c],eax  */
  0x64, 0xa1, 0x0c, 0x0e, 0x00, 0x00, /* mov eax,fs:[0xe0c]  */
  0x89, 0x42, 0x20,                   /* mov [edx+0x20],eax  */
  0x8b, 0x41, 0x14,                   /* mov eax,[ecx+0x14]  */
  0x64, 0xa3, 0x00, 0x00, 0x00, 0x00, /* mov fs:[0x000],eax  */
  0x8b, 0x41, 0x18,                   /* mov eax,[ecx+0x18]  */
  0x64, 0xa3, 0x04, 0x00, 0x00, 0x00, /* mov fs:[0x004],eax  */
  0x8b, 0x41, 0x1c,                   /* mov eax,[ecx+0x1c]  */
  0x64, 0xa3, 0x08, 0x00, 0x00, 0x00, /* mov fs:[0x008],eax  */
  0x8b, 0x41, 0x20,                   /* mov eax,[ecx+0x20]  */
  0x64, 0xa3, 0x0c, 0x0e, 0x00, 0x00, /* mov fs:[0xe0c],eax  */
#endif
  0x89, 0x22,         /* mov [edx],esp      */
  0x8b, 0x21,         /* mov esp,[ecx]      */
  0x58,               /* pop eax            */
  0x89, 0x6a, 0x04,   /* mov [edx+0x04],ebp */
  0x89, 0x72, 0x08,   /* mov [edx+0x08],esi */
  0x89, 0x7a, 0x0c,   /* mov [edx+0x0c],edi */
  0x89, 0x5a, 0x10,   /* mov [edx+0x10],ebx */
  0x8b, 0x69, 0x04,   /* mov ebp,[ecx+0x04] */
  0x8b, 0x71, 0x08,   /* mov esi,[ecx+0x08] */
  0x8b, 0x79, 0x0c,   /* mov edi,[ecx+0x0c] */
  0x8b, 0x59, 0x10,   /* mov ebx,[ecx+0x10] */
  0xff, 0xe0,         /* jmp eax            */
};

#ifdef _WIN32
#include <windows.h>

static void co_init(void)
{
   DWORD old_privileges;
   VirtualProtect(co_swap_function,
         sizeof co_swap_function, PAGE_EXECUTE_READWRITE, &old_privileges);
}
#else
#include <unistd.h>
#include <sys/mman.h>

static void co_init(void)
{
   unsigned long addr = (unsigned long)co_swap_function;
   unsigned long base = addr - (addr % sysconf(_SC_PAGESIZE));
   unsigned long size = (addr - base) + sizeof co_swap_function;
   mprotect((void*)base, size, PROT_READ | PROT_WRITE | PROT_EXEC);
}
#endif

static void crash(void)
{
   assert(0); /* called only if cothread_t entrypoint returns */
}

#ifdef _WIN32
/* An SEH registration record, as the thread's chain links them */
struct co_seh_record
{
   struct co_seh_record *next;
   void *handler;
};

#define CO_SEH_END ((struct co_seh_record*)(long)-1)

static struct co_seh_record *co_seh_head(void)
{
   struct co_seh_record *head;
#if defined(_MSC_VER)
   __asm mov eax, fs:[0]
   __asm mov head, eax
#else
   __asm__ __volatile__("movl %%fs:0, %0" : "=r"(head));
#endif
   return head;
}

/* A new cothread's SEH chain ends as the thread's does, in a record on
 * its own stack: the dispatcher refuses a record outside the stack's
 * bounds, and SEHOP wants the chain's last handler the system's own. */
static long *co_seh_chain(long *top)
{
   struct co_seh_record *last = co_seh_head();
   struct co_seh_record *end;

   while (last && last != CO_SEH_END && last->next != CO_SEH_END)
      last = last->next;
   top         -= 2;
   end          = (struct co_seh_record*)top;
   end->next    = CO_SEH_END;
   end->handler = (last && last != CO_SEH_END) ? last->handler : NULL;
   return top;
}
#endif

cothread_t co_active(void)
{
   if (!co_active_handle)
      co_active_handle = &co_active_buffer;
   return co_active_handle;
}

static void co_prepare(void)
{
   if (!co_swap)
   {
      co_init();
      /* By way of an integer: C89 has no conversion from data to code */
      co_swap = (void (fastcall*)(cothread_t, cothread_t))
         (size_t)co_swap_function;
   }
   if (!co_active_handle)
      co_active_handle = &co_active_buffer;
}

/* A block of size bytes, 16-byte aligned: the context at its base, the
 * stack down from its top */
static cothread_t co_lay_out(cothread_t handle, unsigned int size,
      void (*entrypoint)(void))
{
   long *p        = (long*)((char*)handle + size); /* seek to top of stack */
#ifdef _WIN32
   long *seh      = co_seh_chain(p);
   ((long*)handle)[5] = (long)seh;                 /* SEH chain */
   ((long*)handle)[6] = (long)p;                   /* stack base */
   ((long*)handle)[7] = (long)((char*)handle + 256); /* stack limit */
   ((long*)handle)[8] = (long)handle;              /* deallocation stack */
   p              = seh;
#endif
   *--p           = (long)crash;                   /* crash if entrypoint returns */
   *--p           = (long)entrypoint;              /* start of function */
   *(long*)handle = (long)p;                       /* stack pointer */
   return handle;
}

cothread_t co_create(unsigned int size, void (*entrypoint)(void))
{
   cothread_t handle;
   co_prepare();

   size += 256; /* allocate additional space for storage */
   size &= ~15; /* align stack to 16-byte boundary */

   if ((handle = (cothread_t)malloc(size)))
      co_lay_out(handle, size, entrypoint);
   return handle;
}

cothread_t co_derive(void *memory, unsigned int size,
      void (*entrypoint)(void))
{
   if (!memory || ((unsigned long)memory & 15) || size < 256 + 1024)
      return NULL;
   co_prepare();
   return co_lay_out((cothread_t)memory, size & ~15U, entrypoint);
}

void co_delete(cothread_t handle)
{
   free(handle);
}

void co_switch(cothread_t handle)
{
   register cothread_t co_previous_handle = co_active_handle;
   co_swap(co_active_handle = handle, co_previous_handle);
}

#ifdef __cplusplus
}
#endif
