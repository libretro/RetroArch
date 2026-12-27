/* link_cothread_create: where the platform can reserve memory, a
 * cothread's stack is a thread's default in size, deeper than libco's
 * old 1 MiB, with an inaccessible page below it. A write to that page,
 * and a recursion past the stack's end, kill the process instead of
 * writing over the heap; each runs in a child so the parent can see it
 * die. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libco.h>
#include <memmap.h>
#include <link/link_sched.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define FRAME 4000

static cothread_t main_thread;
static unsigned char *guard;
static unsigned long want_depth;
static volatile unsigned long reached;

static unsigned long recurse(unsigned long n)
{
   volatile unsigned char frame[FRAME];
   frame[0]         = (unsigned char)n;
   frame[FRAME - 1] = (unsigned char)(n >> 8);
   reached          = n;
   if (!n)
      return frame[0];
   return recurse(n - 1) + frame[FRAME - 1];
}

static void entry_deep(void)
{
   recurse(want_depth);
   for (;;)
      co_switch(main_thread);
}

static void entry_poke(void)
{
   *(volatile unsigned char*)guard = 1;
   for (;;)
      co_switch(main_thread);
}

/* In the child: 3 if the cothread came back, which a guard forbids, 2
 * if it could not be made */
static int child(const char *what)
{
   void *stack;
   size_t len;
   cothread_t t;

   main_thread = co_active();
   if (!strcmp(what, "poke"))
      t = link_cothread_create(0, entry_poke, &stack, &len);
   else
   {
      t = link_cothread_create(0, entry_deep, &stack, &len);
      /* past the stack's end, the guard and the context below it */
      want_depth = (unsigned long)(len / FRAME) + 16;
   }
   if (!t || !stack)
      return 2;
   guard = (unsigned char*)stack;
   co_switch(t);
   printf("FAIL: %s came back: nothing below the stack faulted\n", what);
   return 3;
}

/* 1 if the child died of a fault: a signal, or on Windows and under a
 * sanitizer, which end it with a status of their own, any but the
 * child's */
static int died(const char *self, const char *what)
{
#ifdef _WIN32
   char cmd[MAX_PATH + 16];
   STARTUPINFOA si;
   PROCESS_INFORMATION pi;
   DWORD code = 0;
   (void)self;
   snprintf(cmd, sizeof(cmd), "\"%s\" %s", self, what);
   memset(&si, 0, sizeof(si));
   si.cb = sizeof(si);
   if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
      return 0;
   WaitForSingleObject(pi.hProcess, INFINITE);
   GetExitCodeProcess(pi.hProcess, &code);
   CloseHandle(pi.hThread);
   CloseHandle(pi.hProcess);
   /* Wine ends one that overflowed its stack with 0 */
   return code != 2 && code != 3;
#else
   int status;
   pid_t pid = fork();
   (void)self;
   if (pid < 0)
      return 0;
   if (!pid)
   {
      fflush(stdout);
      _exit(child(what));
   }
   if (waitpid(pid, &status, 0) != pid)
      return 0;
   if (WIFSIGNALED(status))
      return WTERMSIG(status) == SIGSEGV || WTERMSIG(status) == SIGBUS
         || WTERMSIG(status) == SIGABRT;
   return WIFEXITED(status) && WEXITSTATUS(status) != 2
      && WEXITSTATUS(status) != 3;
#endif
}

int main(int argc, char **argv)
{
   unsigned errors = 0;
   void *stack;
   size_t len;
   size_t page = mempagesize();
   cothread_t t;

#ifdef _WIN32
   SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
#endif
   if (argc > 1)
      return child(argv[1]);
   if (!page)
   {
      printf("link cothread: skipped, no reservable memory here\n");
      return 0;
   }

   main_thread = co_active();
   if (!(t = link_cothread_create(0, entry_deep, &stack, &len)) || !stack)
   {
      printf("FAIL: no guarded stack where memory can be reserved\n");
      return 1;
   }
#ifndef _WIN32
   if (len < 8 * 1024 * 1024 + page)
   {
      printf("FAIL: the stack was %lu bytes, not a thread's 8 MiB\n",
            (unsigned long)len);
      errors++;
   }
#endif
   /* deeper than libco's old 1 MiB: 2 MiB of frames. A Windows thread
    * has what the program's header says, 1 or 2 MiB unless told */
#ifdef _WIN32
   want_depth = (unsigned long)(len / 4 * 3 / FRAME);
#else
   want_depth = (2UL * 1024 * 1024) / FRAME;
#endif
   co_switch(t);
   if (reached != 0)
   {
      printf("FAIL: a deep recursion on the cothread did not finish\n");
      errors++;
   }
   link_cothread_delete(t, stack, len);

   if (!died(argv[0], "poke"))
   {
      printf("FAIL: a write to the page below the stack did not fault\n");
      errors++;
   }
   if (!died(argv[0], "deep"))
   {
      printf("FAIL: a recursion past the stack's end did not fault\n");
      errors++;
   }
   printf("link cothread: %u errors\n", errors);
   return errors != 0;
}
