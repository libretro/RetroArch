/* Win32 x86: a cothread's SEH chain and stack bounds are its own. An
 * exception raised on a cothread reaches the handler registered on its
 * stack; a handler a cothread left registered when it switched away is
 * not called for another's exception. Elsewhere it builds and skips. */
#include <libco.h>
#include <stdio.h>
#if defined(_WIN32) && (defined(_M_IX86) || defined(__i386__))
#include <windows.h>

struct seh_record
{
   struct seh_record *next;
   void *handler;
};

#define SEH_END ((struct seh_record*)(long)-1)
#define CODE_CHILD  0xE0C0C001UL
#define CODE_PARENT 0xE0C0C002UL

static cothread_t parent, child;
static unsigned errors, child_hits, parent_hits;
static unsigned long child_last, parent_last;
static unsigned long bounds_ok;

static unsigned long fs_read(unsigned off)
{
   unsigned long v;
#if defined(_MSC_VER)
   __asm mov ecx, off
   __asm mov eax, fs:[ecx]
   __asm mov v, eax
#else
   __asm__ __volatile__("movl %%fs:(%1), %0" : "=r"(v) : "r"(off));
#endif
   return v;
}

static void seh_push(struct seh_record *r, void *handler)
{
   r->handler = handler;
   r->next    = (struct seh_record*)fs_read(0);
#if defined(_MSC_VER)
   __asm mov eax, r
   __asm mov fs:[0], eax
#else
   __asm__ __volatile__("movl %0, %%fs:0" : : "r"(r) : "memory");
#endif
}

static void seh_pop(struct seh_record *r)
{
#if defined(_MSC_VER)
   __asm mov eax, r
   __asm mov eax, [eax]
   __asm mov fs:[0], eax
#else
   __asm__ __volatile__("movl %0, %%fs:0" : : "r"(r->next) : "memory");
#endif
}

static EXCEPTION_DISPOSITION __cdecl child_handler(EXCEPTION_RECORD *rec,
      void *frame, CONTEXT *ctx, void *dispatch)
{
   (void)frame; (void)ctx; (void)dispatch;
   if (rec->ExceptionCode == CODE_CHILD || rec->ExceptionCode == CODE_PARENT)
   {
      child_hits++;
      child_last = rec->ExceptionCode;
      return ExceptionContinueExecution;
   }
   return ExceptionContinueSearch;
}

static EXCEPTION_DISPOSITION __cdecl parent_handler(EXCEPTION_RECORD *rec,
      void *frame, CONTEXT *ctx, void *dispatch)
{
   (void)frame; (void)ctx; (void)dispatch;
   if (rec->ExceptionCode == CODE_CHILD || rec->ExceptionCode == CODE_PARENT)
   {
      parent_hits++;
      parent_last = rec->ExceptionCode;
      return ExceptionContinueExecution;
   }
   return ExceptionContinueSearch;
}

static void entry(void)
{
   struct seh_record rec;
   unsigned long here = (unsigned long)&rec;

   /* the TIB's stack bounds are this stack's */
   bounds_ok = here < fs_read(4) && here >= fs_read(8);

   /* raised and handled on the cothread */
   seh_push(&rec, (void*)child_handler);
   RaiseException(CODE_CHILD, 0, 0, NULL);
   /* left registered across a switch away */
   co_switch(parent);
   RaiseException(CODE_CHILD, 0, 0, NULL);
   seh_pop(&rec);
   /* kernel32's own __try, on the cothread */
   OutputDebugStringA("libco seh_test: OutputDebugString on a cothread\n");
   co_switch(parent);
   for (;;)
      co_switch(parent);
}

int main(void)
{
   struct seh_record rec;
   struct seh_record *chain;

   SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
   parent = co_active();
   chain  = (struct seh_record*)fs_read(0);
   if (!(child = co_create(65536, entry)))
      return 2;

   co_switch(child);
   if (child_hits != 1 || child_last != CODE_CHILD || parent_hits)
   {
      printf("FAIL: an exception raised on a cothread missed its handler\n");
      errors++;
   }
   if (!bounds_ok)
   {
      printf("FAIL: the TIB's stack bounds were not the cothread's\n");
      errors++;
   }
   /* back on the main stack, the main thread's chain is the one there */
   if ((struct seh_record*)fs_read(0) != chain)
   {
      printf("FAIL: the cothread's SEH chain was left on the main thread\n");
      errors++;
   }
   seh_push(&rec, (void*)parent_handler);
   RaiseException(CODE_PARENT, 0, 0, NULL);
   seh_pop(&rec);
   if (parent_hits != 1 || parent_last != CODE_PARENT || child_hits != 1)
   {
      printf("FAIL: a cothread's switched-out handler took the main"
            " thread's exception\n");
      errors++;
   }
   co_switch(child);
   if (child_hits != 2 || parent_hits != 1)
   {
      printf("FAIL: the cothread's handler was lost across a switch\n");
      errors++;
   }
   co_switch(child);
   co_delete(child);
   printf("libco seh: %u errors\n", errors);
   return errors != 0;
}
#else
int main(void)
{
   printf("libco seh: skipped, not Win32 x86\n");
   return 0;
}
#endif
