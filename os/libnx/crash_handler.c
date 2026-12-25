/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - Craig Carnell
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

/* The faults of the program, for libounce builds with DEBUG=1 or
 * HAVE_DYNAMIC=1.
 *
 * libounce calls the one handler the program had when it started, so a
 * core that is loaded later never gets its own: it asks for the faults
 * with libnx_set_fault_handler(), and has them first. What it does not
 * take is a crash.
 *
 * The crash log is opened once at init and kept open in a DEBUG=1 build,
 * and at the crash in any other; the handlers format into a static buffer
 * and write it with one write(), so nothing allocates or takes a stdio
 * lock while the process is in an unknown state. Addresses are only read
 * after svcQueryMemory says they are mapped and readable. */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <switch.h>

#define CRASH_LOG_DIR     "/retroarch"
#define CRASH_LOG_PATH    CRASH_LOG_DIR "/retroarch-crash.log"
#define CRASH_LOG_OLD     CRASH_LOG_DIR "/retroarch-crash.old.log"
#define CRASH_FRAMES_MAX  32
#define CRASH_STACK_WORDS 16

/* libnx runs __libnx_exception_handler on this stack; its weak default
 * (1 KiB) is too small for formatted output. */
__attribute__((aligned(16))) u8 __nx_exception_stack[0x10000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);

static char   crash_buf[8192];
static size_t crash_len;
static int    crash_fd = -1;

/* Does not return from a fault that is the core's own: it goes on where
 * that was. false: not one. */
typedef bool (*libnx_fault_handler_t)(ThreadExceptionDump *ctx);
static libnx_fault_handler_t core_fault_handler;

/* For a core, by name. NULL: no more of them, before the core goes. */
void libnx_set_fault_handler(libnx_fault_handler_t handler);
void libnx_crash_handler_init(void);
void __libnx_exception_handler(ThreadExceptionDump *ctx);

static void crash_printf(const char *fmt, ...)
{
   int n;
   va_list ap;
   if (crash_len >= sizeof(crash_buf) - 1)
      return;
   va_start(ap, fmt);
   n = vsnprintf(crash_buf + crash_len, sizeof(crash_buf) - crash_len,
         fmt, ap);
   va_end(ap);
   if (n > 0)
   {
      crash_len += (size_t)n;
      if (crash_len > sizeof(crash_buf) - 1)
         crash_len = sizeof(crash_buf) - 1;
   }
}

static void crash_flush(void)
{
   if (crash_fd < 0)
      crash_fd = open(CRASH_LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
   if (crash_fd >= 0 && crash_len)
      write(crash_fd, crash_buf, crash_len);
   crash_len = 0;
}

static bool crash_readable(u64 addr, u64 len)
{
   MemoryInfo info;
   u32 page;
   if (R_FAILED(svcQueryMemory(&info, &page, addr)))
      return false;
   if (info.type == MemType_Unmapped || !(info.perm & Perm_R))
      return false;
   return addr + len <= info.addr + info.size;
}

/* Start of the mapping holding this code: subtract from a PC for addr2line */
static u64 crash_text_base(void)
{
   MemoryInfo info;
   u32 page;
   if (R_FAILED(svcQueryMemory(&info, &page,
         (u64)(uintptr_t)&crash_readable)))
      return 0;
   return info.addr;
}

static void crash_walk_frames(u64 fp, u64 sp)
{
   int n;
   crash_printf("Frames (frame-pointer chain):\n");
   for (n = 0; n < CRASH_FRAMES_MAX; n++)
   {
      const u64 *frame;
      if ((fp & 15) || fp < sp || !crash_readable(fp, 16))
         break;
      frame = (const u64*)(uintptr_t)fp;
      crash_printf("  #%-2d lr=0x%016llx fp=0x%016llx\n", n,
            (unsigned long long)frame[1], (unsigned long long)fp);
      if (frame[0] <= fp)
         break;
      fp = frame[0];
   }
}

static void crash_signal_handler(int sig)
{
   crash_printf("\n=== SIGNAL %d (abort) ===\n", sig);
   crash_printf("text base=0x%016llx thread=0x%x\n",
         (unsigned long long)crash_text_base(),
         (unsigned)threadGetCurHandle());
   crash_walk_frames((u64)(uintptr_t)__builtin_frame_address(0),
         (u64)(uintptr_t)__builtin_frame_address(0));
   crash_flush();
   svcExitProcess();
}

void libnx_set_fault_handler(libnx_fault_handler_t handler)
{
   __atomic_store_n(&core_fault_handler, handler, __ATOMIC_RELEASE);
}

void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
   int i;
   u64 sp = ctx->sp.x;
   libnx_fault_handler_t handler = __atomic_load_n(&core_fault_handler,
         __ATOMIC_ACQUIRE);

   if (handler)
      handler(ctx);

   crash_printf("\n=== EXCEPTION ===\n");
   crash_printf("desc=0x%x esr=0x%08x far=0x%016llx pstate=0x%08x\n",
         ctx->error_desc, ctx->esr, (unsigned long long)ctx->far.x,
         ctx->pstate);
   crash_printf("text base=0x%016llx thread=0x%x\n",
         (unsigned long long)crash_text_base(),
         (unsigned)threadGetCurHandle());
   crash_printf("pc=0x%016llx lr=0x%016llx sp=0x%016llx fp=0x%016llx\n",
         (unsigned long long)ctx->pc.x, (unsigned long long)ctx->lr.x,
         (unsigned long long)sp, (unsigned long long)ctx->fp.x);

   for (i = 0; i < 29; i++)
      crash_printf("x%-2d=0x%016llx%s", i,
            (unsigned long long)ctx->cpu_gprs[i].x,
            ((i & 3) == 3 || i == 28) ? "\n" : "  ");

   if (crash_readable(sp, CRASH_STACK_WORDS * 8))
   {
      const u64 *stack = (const u64*)(uintptr_t)sp;
      crash_printf("Stack at sp:\n");
      for (i = 0; i < CRASH_STACK_WORDS; i++)
         crash_printf("  0x%016llx: 0x%016llx\n",
               (unsigned long long)(sp + i * 8),
               (unsigned long long)stack[i]);
   }
   else
      crash_printf("Stack at sp: not readable\n");

   crash_walk_frames(ctx->fp.x, sp);
   crash_printf("=== END ===\n");
   crash_flush();
   svcExitProcess();
}

void libnx_crash_handler_init(void)
{
   /* Keep the previous run's log: a relaunch after a crash must not
    * wipe it before it is read. */
   mkdir(CRASH_LOG_DIR, 0777);
   remove(CRASH_LOG_OLD);
   rename(CRASH_LOG_PATH, CRASH_LOG_OLD);

   crash_fd = open(CRASH_LOG_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
   crash_printf("RetroArch crash handler armed, text base=0x%016llx\n",
         (unsigned long long)crash_text_base());
   crash_flush();

   /* Hardware faults reach __libnx_exception_handler; only abort() and
    * assert() arrive as a signal. */
   signal(SIGABRT, crash_signal_handler);
}
