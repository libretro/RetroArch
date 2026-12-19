/*
 * RetroArch MTP background service.
 * SPDX-License-Identifier: ISC
 */
#include "mtp_service.h"
#include "mtp.h"
#include "mtp_status.h"
#include "mtp_transport.h"

#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "../../../verbosity.h"
#include "../../../version.h"

static volatile int g_mtp_stop = 0;
static bool g_mtp_initialized = false;
static bool g_mtp_worker_running = false;
#ifdef HAVE_THREADS
static Thread g_mtp_worker;
#endif

static void mtp_worker_main(void *arg)
{
   (void)arg;
   mtp_run();
}

static void mtp_read_serial(char *out, size_t sz)
{
   SetSysSerialNumber sn;

   snprintf(out, sz, "RETROARCH0001");
   if (R_SUCCEEDED(setsysInitialize()))
   {
      memset(&sn, 0, sizeof(sn));
      if (R_SUCCEEDED(setsysGetSerialNumber(&sn)) && sn.number[0])
         snprintf(out, sz, "%s", sn.number);
      setsysExit();
   }
}

void mtp_service_init(void)
{
#ifdef HAVE_THREADS
   char serial[32];
   static const char version[] = "RetroArch " PACKAGE_VERSION;
   mtp_config_t cfg;
   Result trc = 0;

   if (g_mtp_initialized)
      return;

   g_mtp_stop = 0;
   status_init();

   mtp_read_serial(serial, sizeof(serial));
   tp_set_serial(serial);
   tp_set_stop_flag(&g_mtp_stop);

   memset(&cfg, 0, sizeof(cfg));
   cfg.root_path     = "sdmc:/";
   cfg.storage_desc  = "SD Card";
   cfg.manufacturer  = "Nintendo";
#ifdef __SWITCH2__
   cfg.model         = "Switch 2";
   cfg.friendly_name = "Nintendo Switch 2";
#else
   cfg.model         = "Switch";
   cfg.friendly_name = "Nintendo Switch";
#endif
   cfg.version       = version;
   cfg.serial        = serial;
   cfg.stop          = &g_mtp_stop;
   cfg.buf_size      = 4u << 20;

   if (!mtp_init(&cfg))
   {
      RARCH_ERR("[MTP] Out of memory allocating transfer buffers.\n");
      return;
   }

   if (tp_init() != TP_OK)
   {
      u32 rc = tp_last_result();
      RARCH_ERR("[MTP] USB setup failed at \"%s\": error %04u-%04u (0x%X).\n",
            tp_last_step(), 2000 + R_MODULE(rc), R_DESCRIPTION(rc), rc);
      mtp_exit();
      return;
   }

   /* Priority 0x30 (lower than RetroArch's main thread 0x2C) so USB/SD I/O
    * does not preempt audio/video frame pacing. */
   trc = threadCreate(&g_mtp_worker, mtp_worker_main, NULL, NULL, 0x20000, 0x30, -2);
   if (R_FAILED(trc) || R_FAILED(trc = threadStart(&g_mtp_worker)))
   {
      RARCH_ERR("[MTP] Could not start worker thread: error %04u-%04u (0x%X).\n",
            2000 + R_MODULE(trc), R_DESCRIPTION(trc), trc);
      tp_exit();
      mtp_exit();
      return;
   }

   g_mtp_worker_running = true;
   g_mtp_initialized    = true;
   RARCH_LOG("[MTP] Responder started (buffers: 2 x %u MiB).\n",
         (unsigned)(mtp_buf_size() >> 20));
#endif
}

void mtp_service_deinit(void)
{
   if (!g_mtp_initialized)
      return;

   g_mtp_stop = 1;
#ifdef HAVE_THREADS
   if (g_mtp_worker_running)
   {
      threadWaitForExit(&g_mtp_worker);
      threadClose(&g_mtp_worker);
      g_mtp_worker_running = false;
   }
#endif
   tp_exit();
   mtp_exit();
   g_mtp_initialized = false;
   RARCH_LOG("[MTP] Responder stopped.\n");
}
