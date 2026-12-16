/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/* Native Windows adapter tests; no optical drive or region changes. */
#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <ntddcdvd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static BOOL WINAPI dvd_test_ioctl(HANDLE, DWORD, LPVOID, DWORD, LPVOID, DWORD,
                                  LPDWORD, LPOVERLAPPED);
#define DeviceIoControl dvd_test_ioctl
#include "../../../cdrom/cdrom.c"
#undef DeviceIoControl
static unsigned failures, rpc_type = 1, rpc_scheme = 1;
static unsigned starts, ends, reads, sends, guard_reads;
static bool short_read, fail_guard, short_start, invalid_start;
static uint8_t sector_key[2052];
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)
static BOOL WINAPI dvd_test_ioctl(HANDLE handle, DWORD code, LPVOID input,
                                  DWORD input_size, LPVOID output,
                                  DWORD output_size, LPDWORD actual,
                                  LPOVERLAPPED overlap)
{
   DVD_COPY_PROTECT_KEY *key = (DVD_COPY_PROTECT_KEY *)input;
   unsigned i, payload;
   CHECK(handle == (HANDLE)1 && !overlap);
   *actual = 0;
   if (code == IOCTL_SCSI_PASS_THROUGH_DIRECT)
   {
      SCSI_PASS_THROUGH_DIRECT *s = (SCSI_PASS_THROUGH_DIRECT *)input;
      uint8_t *p = (uint8_t *)s->DataBuffer;
      CHECK(s->Cdb[0] == 0xa4 && s->Cdb[10] == 8);
      CHECK(s->DataTransferLength == 8);
      guard_reads++;
      if (fail_guard)
      {
         s->ScsiStatus = 2;
         return TRUE;
      }
      memset(p, 0, 8);
      p[1] = 6;
      p[4] = (uint8_t)((rpc_type << 6) | 4);
      p[5] = 0xfd;
      p[6] = (uint8_t)rpc_scheme;
      *actual = input_size;
      return TRUE;
   }
   if (code == IOCTL_DVD_START_SESSION)
   {
      CHECK(!input && !input_size && output_size == sizeof(DVD_SESSION_ID));
      *(DVD_SESSION_ID *)output = invalid_start ? 0xffffffffu : 2;
      *actual = short_start ? 0 : sizeof(DVD_SESSION_ID);
      starts++;
      return TRUE;
   }
   if (code == IOCTL_DVD_END_SESSION)
   {
      CHECK(input_size == sizeof(DVD_SESSION_ID));
      CHECK(*(DVD_SESSION_ID *)input == 2 && !output && !output_size);
      ends++;
      return TRUE;
   }
   CHECK(code == IOCTL_DVD_READ_KEY || code == IOCTL_DVD_SEND_KEY);
   CHECK(key->SessionId == 2 && key->KeyLength == input_size);
   CHECK(input == output && input_size == output_size);
   payload = key->KeyType == DvdChallengeKey ? 10
             : key->KeyType == DvdDiskKey    ? 2048
                                             : 5;
   if (code == IOCTL_DVD_SEND_KEY)
   {
      sends++;
      CHECK(key->KeyType == DvdChallengeKey || key->KeyType == DvdBusKey2);
      for (i = 0; i < payload; i++)
         CHECK(key->KeyData[i] == (uint8_t)(i + 11));
      return TRUE;
   }
   reads++;
   CHECK(key->KeyType != DvdSetRpcKey && key->KeyType != DvdGetRpcKey);
   if (key->KeyType == DvdAsf)
   {
      DVD_ASF *asf = (DVD_ASF *)key->KeyData;
      memset(asf, 0, sizeof(*asf));
      asf->SuccessFlag = 1;
      payload = sizeof(*asf);
   }
   else
   {
      if (key->KeyType == DvdTitleKey)
      {
         CHECK(key->Parameters.TitleOffset.QuadPart ==
               (LONGLONG)0x12345678 * 2048);
         key->KeyFlags = 0x78;
      }
      for (i = 0; i < payload; i++)
         key->KeyData[i] = (uint8_t)(i + 27);
   }
   *actual = short_read
                 ? 0
                 : (DWORD)(offsetof(DVD_COPY_PROTECT_KEY, KeyData) + payload);
   return TRUE;
}
static void issue(libretro_vfs_implementation_file *file, unsigned opcode,
                  unsigned format, size_t bytes)
{
   uint8_t cdb[12];
   size_t transferred = 999;
   unsigned i;
   memset(cdb, 0, sizeof(cdb));
   cdb[0] = (uint8_t)opcode;
   cdb[8] = (uint8_t)(bytes >> 8);
   cdb[9] = (uint8_t)bytes;
   cdb[10] = (uint8_t)(128 | (opcode == 0xad ? 0 : format));
   if (opcode == 0xad)
      cdb[7] = (uint8_t)format;
   if (format == 4)
   {
      cdb[2] = 0x12;
      cdb[3] = 0x34;
      cdb[4] = 0x56;
      cdb[5] = 0x78;
   }
   memset(sector_key, 0, sizeof(sector_key));
   for (i = 0; i < 10; i++)
      sector_key[4 + i] = (uint8_t)(i + 11);
   CHECK(cdrom_dvd_command(file, cdb,
                           opcode == 0xa3 ? CDROM_DVD_WRITE
                           : format == 63 ? CDROM_DVD_NONE
                                          : CDROM_DVD_READ,
                           bytes ? sector_key : NULL, bytes,
                           &transferred) == 0);
   CHECK(transferred == bytes);
   if (opcode != 0xa3 && format != 63)
   {
      CHECK(sector_key[0] == (bytes - 2) / 256);
      CHECK(sector_key[1] == (uint8_t)(bytes - 2));
      if (format == 5)
         CHECK(sector_key[7] == 1);
      else
      {
         unsigned payload = opcode == 0xad ? 2048 : format == 1 ? 10 : 5;
         unsigned start = format == 4 ? 5 : 4;
         for (i = 0; i < payload; i++)
            CHECK(sector_key[start + i] == (uint8_t)(i + 27));
         if (format == 4)
            CHECK(sector_key[4] == 0xf0);
      }
   }
}
int main(void)
{
   libretro_vfs_implementation_file file;
   uint8_t cdb[12] = {0xa4, 0, 0, 0, 0, 0, 0, 0, 0, 8, 0, 0};
   size_t transferred;
   memset(&file, 0, sizeof(file));
   file.fh = (HANDLE)1;
   rpc_type = 0;
   CHECK(cdrom_dvd_command_native_win32(&file, cdb, sector_key, 8) == -1);
   CHECK(!starts && !reads && !sends);
   rpc_type = 1;
   rpc_scheme = 0;
   CHECK(cdrom_dvd_command_native_win32(&file, cdb, sector_key, 8) == -1);
   CHECK(!starts && !reads && !sends);
   rpc_scheme = 1;
   fail_guard = true;
   CHECK(cdrom_dvd_command_native_win32(&file, cdb, sector_key, 8) == -1);
   CHECK(!starts && !reads && !sends);
   fail_guard = false;
   short_start = true;
   CHECK(cdrom_dvd_command_native_win32(&file, cdb, sector_key, 8) == 1);
   CHECK(!file.dvd_native_agids && !ends);
   short_start = false;
   invalid_start = true;
   CHECK(cdrom_dvd_command_native_win32(&file, cdb, sector_key, 8) == 1);
   CHECK(!file.dvd_native_agids && !ends);
   invalid_start = false;
   CHECK(!cdrom_dvd_command(&file, cdb, CDROM_DVD_READ, sector_key, 8,
                            &transferred));
   CHECK(transferred == 8 && starts == 3 && file.dvd_native_agids == 4);
   CHECK(sector_key[1] == 6 && sector_key[7] == 128);
   issue(&file, 0xa3, 1, 16);
   issue(&file, 0xa4, 2, 12);
   issue(&file, 0xa4, 1, 16);
   issue(&file, 0xa3, 3, 12);
   issue(&file, 0xad, 2, 2052);
   issue(&file, 0xa4, 4, 12);
   issue(&file, 0xa4, 5, 8);
   short_read = true;
   cdb[10] = 128 | 1;
   cdb[9] = 16;
   memset(sector_key, 0x5a, sizeof(sector_key));
   CHECK(cdrom_dvd_command(&file, cdb, CDROM_DVD_READ, sector_key, 16,
                           &transferred));
   CHECK(!transferred && sector_key[0] == 0x5a);
   short_read = false;
   cdb[10] = 64 | 63;
   cdb[9] = 0;
   CHECK(cdrom_dvd_command_native_win32(&file, cdb, NULL, 0) == -1);
   CHECK(!ends);
   issue(&file, 0xa4, 63, 0);
   CHECK(ends == 1 && !file.dvd_native_agids);
   CHECK(starts == 3 && sends == 2 && reads == 6 && guard_reads == 6);
   printf("Windows DVD IOCTL: %u failures\n", failures);
   return failures ? 1 : 0;
}
