#include "../common.h"
#include <ctype.h>
#include <string.h>

static Handle hbldrHandle;
static char __attribute__((aligned(4))) s_target_buf[0x400];

static bool init(void)
{
   return R_SUCCEEDED(svcConnectToPort(&hbldrHandle, "hb:ldr"));
}

static Result HBLDR_SetTarget(const char* path)
{
   Result rc;
   u32* cmdbuf = getThreadCommandBuffer();

   memset(s_target_buf, 0, sizeof(s_target_buf));
   if (path[0] == '/')
      strncpy(s_target_buf, path, sizeof(s_target_buf) - 1);
   else
   {
      s_target_buf[0] = '/';
      strncpy(s_target_buf + 1, path, sizeof(s_target_buf) - 2);
   }

   cmdbuf[0] = IPC_MakeHeader(2, 0, 2);
   cmdbuf[1] = IPC_Desc_StaticBuffer(sizeof(s_target_buf), 0);
   cmdbuf[2] = (u32)s_target_buf;

   rc = svcSendSyncRequest(hbldrHandle);
   if (R_SUCCEEDED(rc))
      rc = cmdbuf[1];
   return rc;
}

static Result HBLDR_SetArgv(const void* buffer, u32 size)
{
   Result rc;
   u32* cmdbuf = getThreadCommandBuffer();

   cmdbuf[0] = IPC_MakeHeader(3, 0, 2);
   cmdbuf[1] = IPC_Desc_StaticBuffer(size, 1);
   cmdbuf[2] = (u32)buffer;

   rc = svcSendSyncRequest(hbldrHandle);
   if (R_SUCCEEDED(rc))
      rc = cmdbuf[1];
   return rc;
}

static void deinit(void)
{
   if (hbldrHandle)
   {
      svcCloseHandle(hbldrHandle);
      hbldrHandle = 0;
   }
}

static void launchFile(const char* path,
      argData_s* args, executableMetadata_s* em)
{
   (void)em;
   if (tolower((unsigned char)path[0]) == 's' &&
       tolower((unsigned char)path[1]) == 'd' &&
       tolower((unsigned char)path[2]) == 'm' &&
       tolower((unsigned char)path[3]) == 'c' &&
       path[4] == ':')
   {
      path += 5;
   }
   HBLDR_SetTarget(path);
   HBLDR_SetArgv(args->buf, sizeof(args->buf));
   deinit();
}

const loaderFuncs_s loader_Rosalina =
{
   .name = "Rosalina",
   .init = init,
   .deinit = deinit,
   .launchFile = launchFile,
};
