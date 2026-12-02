/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 libretro team */

#ifdef __SWITCH2__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <switch.h>
#include <switch/kernel/mutex.h>

#include "../../retroarch.h"
#include "../../verbosity.h"
#include "crash_handler.h"

#define CRASH_LOG_PATH "/retroarch/retroarch-crash.log"

static Mutex sw2_crash_mutex;
static char sw2_crash_buf[16 * 1024];
static size_t sw2_crash_len;

/* Signal handler for crashes - try to get PC from stack */
static void sw2_signal_handler(int sig)
{
   FILE *f = fopen(CRASH_LOG_PATH, "ab");
   if (f)
   {
      u64 lr, sp, fp;
      int i;
      
      fprintf(f, "\n=== SIGNAL CAUGHT ===\n");
      fprintf(f, "Signal: %d (%s)\n", sig, strsignal(sig));
      
      /* Capture registers */
      __asm__ volatile("mov %0, x30" : "=r"(lr));
      __asm__ volatile("mov %0, sp" : "=r"(sp));
      __asm__ volatile("mov %0, x29" : "=r"(fp));
      
      fprintf(f, "PC (from LR): 0x%llx\n", (unsigned long long)lr);
      fprintf(f, "SP: 0x%llx\n", (unsigned long long)sp);
      fprintf(f, "FP: 0x%llx\n", (unsigned long long)fp);
      
      /* Try to unwind stack using FP chain */
      fprintf(f, "\nStack trace:\n");
      for (i = 0; i < 20 && fp; i++)
      {
         u64 *frame = (u64 *)fp;
         u64 next_fp, return_addr;
         
         if ((fp & 15) || fp < sp)
            break;
         
         return_addr = frame[1];
         fprintf(f, "Frame %d: PC=0x%llx FP=0x%llx\n", i, (unsigned long long)return_addr, (unsigned long long)fp);
         
         next_fp = frame[0];
         if (next_fp <= fp)
            break;
         fp = next_fp;
      }
      
      fflush(f);
      fclose(f);
   }
   
   svcExitProcess();
}

void switch2_crash_handler_init(void)
{
   mutexInit(&sw2_crash_mutex);
   
   /* Log initialization */
   FILE *f = fopen(CRASH_LOG_PATH, "ab");
   if (f)
   {
      fputs("=== RetroArch Crash Handler Initialized ===\n", f);
      fputs("Load base for address decoding: 0xaac5e68\n", f);
      fflush(f);
      fclose(f);
   }
   
   /* Register signal handlers for common crash signals */
   signal(SIGSEGV, sw2_signal_handler);
   signal(SIGABRT, sw2_signal_handler);
   signal(SIGBUS, sw2_signal_handler);
   signal(SIGFPE, sw2_signal_handler);
   signal(SIGILL, sw2_signal_handler);
}

void switch2_crash_handler_deinit(void)
{
   mutexLock(&sw2_crash_mutex);
   if (sw2_crash_len)
   {
      FILE *f = fopen(CRASH_LOG_PATH, "ab");
      if (f)
      {
         fwrite(sw2_crash_buf, 1, sw2_crash_len, f);
         fclose(f);
      }
      sw2_crash_len = 0;
   }
   mutexUnlock(&sw2_crash_mutex);
}

/* Crash breadcrumbs: registers and frame-pointer chain to the trace file. */
void __libnx_exception_handler(ThreadExceptionDump *ctx)
{
   FILE *f;
   
   f = fopen(CRASH_LOG_PATH, "ab");
   if (f)
   {
      u64 fp = ctx->fp.x;
      int n;

      fprintf(f, "\n=== EXCEPTION HANDLER CALLED ===\n");
      fprintf(f, "EXCEPTION desc=0x%x esr=0x%x pc=0x%llx lr=0x%llx sp=0x%llx fp=0x%llx far=0x%llx\n",
            ctx->error_desc, ctx->esr, (unsigned long long)ctx->pc.x,
            (unsigned long long)ctx->lr.x, (unsigned long long)ctx->sp.x,
            (unsigned long long)ctx->fp.x, (unsigned long long)ctx->far.x);
      fprintf(f, "EXCEPTION handler=0x%llx\n", (unsigned long long)(uintptr_t)&__libnx_exception_handler);

      for (n = 0; n < 24; n++)
      {
         u64 *frame;
         if ((fp & 15) || fp <= ctx->sp.x || fp - ctx->sp.x > 0x1000000)
            break;
         frame = (u64*)fp;
         fprintf(f, "EXCEPTION frame %d lr=0x%llx\n", n, (unsigned long long)frame[1]);
         fp = frame[0];
      }

      fflush(f);
      fclose(f);
   }

   svcExitProcess();
}

#endif
