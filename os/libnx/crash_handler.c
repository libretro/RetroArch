/* SPDX-License-Identifier: GPL-2.0-only */
/* Copyright (C) 2026 libretro team */

#ifdef __SWITCH2__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include <switch.h>
#include <switch/kernel/mutex.h>

#include "../../retroarch.h"
#include "../../verbosity.h"
#include "crash_handler.h"

#define CRASH_LOG_PATH "/retroarch/retroarch-crash.log"

static Mutex sw2_crash_mutex;
static char sw2_crash_buf[16 * 1024];
static size_t sw2_crash_len;

static void sw2_dump_registers(FILE *f, ThreadExceptionDump *ctx)
{
   fprintf(f, "=== CPU REGISTERS ===\n");
   fprintf(f, "X0:  0x%016llx  X1:  0x%016llx  X2:  0x%016llx  X3:  0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[0].x, (unsigned long long)ctx->cpu_gprs[1].x,
         (unsigned long long)ctx->cpu_gprs[2].x, (unsigned long long)ctx->cpu_gprs[3].x);
   fprintf(f, "X4:  0x%016llx  X5:  0x%016llx  X6:  0x%016llx  X7:  0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[4].x, (unsigned long long)ctx->cpu_gprs[5].x,
         (unsigned long long)ctx->cpu_gprs[6].x, (unsigned long long)ctx->cpu_gprs[7].x);
   fprintf(f, "X8:  0x%016llx  X9:  0x%016llx  X10: 0x%016llx  X11: 0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[8].x, (unsigned long long)ctx->cpu_gprs[9].x,
         (unsigned long long)ctx->cpu_gprs[10].x, (unsigned long long)ctx->cpu_gprs[11].x);
   fprintf(f, "X12: 0x%016llx  X13: 0x%016llx  X14: 0x%016llx  X15: 0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[12].x, (unsigned long long)ctx->cpu_gprs[13].x,
         (unsigned long long)ctx->cpu_gprs[14].x, (unsigned long long)ctx->cpu_gprs[15].x);
   fprintf(f, "X16: 0x%016llx  X17: 0x%016llx  X18: 0x%016llx  X19: 0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[16].x, (unsigned long long)ctx->cpu_gprs[17].x,
         (unsigned long long)ctx->cpu_gprs[18].x, (unsigned long long)ctx->cpu_gprs[19].x);
   fprintf(f, "X20: 0x%016llx  X21: 0x%016llx  X22: 0x%016llx  X23: 0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[20].x, (unsigned long long)ctx->cpu_gprs[21].x,
         (unsigned long long)ctx->cpu_gprs[22].x, (unsigned long long)ctx->cpu_gprs[23].x);
   fprintf(f, "X24: 0x%016llx  X25: 0x%016llx  X26: 0x%016llx  X27: 0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[24].x, (unsigned long long)ctx->cpu_gprs[25].x,
         (unsigned long long)ctx->cpu_gprs[26].x, (unsigned long long)ctx->cpu_gprs[27].x);
   fprintf(f, "X28: 0x%016llx  X29: 0x%016llx  X30: 0x%016llx  SP:  0x%016llx\n",
         (unsigned long long)ctx->cpu_gprs[28].x, (unsigned long long)ctx->fp.x,
         (unsigned long long)ctx->lr.x, (unsigned long long)ctx->sp.x);
   fprintf(f, "\nControl Registers:\n");
   fprintf(f, "PC:  0x%016llx  PSTATE: 0x%016llx\n",
         (unsigned long long)ctx->pc.x, (unsigned long long)ctx->pstate);
}

static void sw2_dump_stack_memory(FILE *f, u64 sp, size_t bytes)
{
   size_t i;
   fprintf(f, "\n=== STACK MEMORY (from SP) ===\n");
   fprintf(f, "Address        : Data (8 bytes each)\n");
   for (i = 0; i < bytes; i += 8)
   {
      u64 addr = sp + i;
      u64 *ptr = (u64 *)addr;
      fprintf(f, "0x%016llx: 0x%016llx\n", (unsigned long long)addr, (unsigned long long)*ptr);
   }
}

/* Signal handler for crashes - try to get PC from stack */
static void sw2_signal_handler(int sig)
{
   FILE *f = fopen(CRASH_LOG_PATH, "ab");
   u64 lr, sp, fp;
   int i;
   time_t now;
   struct tm *tm_info;
   char timestamp[64];

   if (f)
   {
      time(&now);
      tm_info = localtime(&now);
      if (!tm_info || !strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", tm_info))
         strcpy(timestamp, "unavailable");

      fprintf(f, "\n=== SIGNAL CAUGHT ===\n");
      fprintf(f, "Crash Time: %s\n", timestamp);
      fprintf(f, "Signal: %d (%s)\n", sig, strsignal(sig));
      fprintf(f, "Thread handle: 0x%x\n", (unsigned int)threadGetCurHandle());
      fprintf(f, "Note: signal() provides no fault-time register context; LR/SP/FP below are handler state.\n");

      __asm__ volatile("mov %0, x30" : "=r"(lr));
      __asm__ volatile("mov %0, sp" : "=r"(sp));
      __asm__ volatile("mov %0, x29" : "=r"(fp));

      fprintf(f, "Signal-handler LR: 0x%llx\n", (unsigned long long)lr);
      fprintf(f, "SP: 0x%llx\n", (unsigned long long)sp);
      fprintf(f, "FP: 0x%llx\n", (unsigned long long)fp);

      sw2_dump_stack_memory(f, sp, 128);

      fprintf(f, "\nStack trace:\n");
      for (i = 0; i < 20 && fp; i++)
      {
         u64 *frame = (u64 *)fp;
         u64 next_fp, return_addr;

         if ((fp & 15) || fp < sp || fp - sp > 0x1000000)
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
   time_t now;
   struct tm *tm_info;
   char timestamp[64];

   mutexInit(&sw2_crash_mutex);

   /* Wipe the log file on startup (truncate mode) */
   FILE *f = fopen(CRASH_LOG_PATH, "w");
   if (f)
   {
      time(&now);
      tm_info = localtime(&now);
      strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", tm_info);

      fprintf(f, "=== RetroArch Crash Handler Initialized ===\n");
      fprintf(f, "Timestamp: %s\n", timestamp);
      fprintf(f, "\n");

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
      time_t now;
      struct tm *tm_info;
      char timestamp[64];

      time(&now);
      tm_info = localtime(&now);
      strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", tm_info);

      fprintf(f, "\n=== EXCEPTION HANDLER CALLED ===\n");
      fprintf(f, "Crash Time: %s\n", timestamp);
      fprintf(f, "Thread handle: 0x%x\n", (unsigned int)threadGetCurHandle());

      fprintf(f, "\nException Details:\n");
      fprintf(f, "Error Description: 0x%x\n", ctx->error_desc);
      fprintf(f, "ESR (Exception Syndrome Register): 0x%x\n", ctx->esr);
      fprintf(f, "FAR (Fault Address Register): 0x%llx\n", (unsigned long long)ctx->far.x);

      fprintf(f, "\nProgram Counter and Registers:\n");
      fprintf(f, "PC (Program Counter): 0x%llx\n", (unsigned long long)ctx->pc.x);
      fprintf(f, "LR (Link Register):   0x%llx\n", (unsigned long long)ctx->lr.x);
      fprintf(f, "SP (Stack Pointer):   0x%llx\n", (unsigned long long)ctx->sp.x);
      fprintf(f, "FP (Frame Pointer):   0x%llx\n", (unsigned long long)ctx->fp.x);

      /* Dump all CPU registers */
      sw2_dump_registers(f, ctx);

      /* Dump stack memory around SP for debugging local variables */
      sw2_dump_stack_memory(f, ctx->sp.x, 128);

      fprintf(f, "\n=== STACK UNWINDING ===\n");
      for (n = 0; n < 32; n++)
      {
         u64 *frame;
         if ((fp & 15) || fp <= ctx->sp.x || fp - ctx->sp.x > 0x1000000)
            break;
         frame = (u64*)fp;
         fprintf(f, "Frame %2d: LR=0x%016llx FP=0x%016llx\n", n,
               (unsigned long long)frame[1], (unsigned long long)fp);
         fp = frame[0];
      }

      fprintf(f, "\n=== END OF CRASH DUMP ===\n\n");
      fflush(f);
      fclose(f);
   }

   svcExitProcess();
}

#endif
