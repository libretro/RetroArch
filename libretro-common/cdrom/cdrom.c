/* Copyright  (C) 2010-2020 The RetroArch team
*
* ---------------------------------------------------------------------------------------
* The following license statement only applies to this file (cdrom.c).
* ---------------------------------------------------------------------------------------
*
* Permission is hereby granted, free of charge,
* to any person obtaining a copy of this software and associated documentation files (the "Software"),
* to deal in the Software without restriction, including without limitation the rights to
* use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
* and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
*
* The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
*
* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
* INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
* FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
* WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
* OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
*/

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <cdrom/cdrom.h>
#include <libretro.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <compat/strl.h>
#include <compat/strcasestr.h>
#include <retro_math.h>
#include <retro_timers.h>
#include <streams/file_stream.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>
#include <vfs/vfs_implementation.h>
#include <vfs/vfs_implementation_cdrom.h>
#include <vfs/vfs_implementation_file.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <memalign.h>

#include <math.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <unistd.h>
#endif

#if defined(__linux__) && !defined(ANDROID)
#include <sys/ioctl.h>
#include <scsi/sg.h>
#include <fcntl.h>
#include <linux/limits.h>
#endif

#if defined(_WIN32) && !defined(_XBOX)
#include <windows.h>
#include <winioctl.h>
#include <ntddscsi.h>
#include <stddef.h>

/* ntddcdvd.h's key pieces, under this file's names: that header brings
 * ntddstor.h, whose storage GUIDs winioctl.h defines again, and in a
 * unity build that set INITGUID (griffin) both copies are definitions. */
#define CDROM_IOCTL_DVD(fn, access) \
   CTL_CODE(0x00000033 /* FILE_DEVICE_DVD */, fn, METHOD_BUFFERED, access)
#define CDROM_IOCTL_DVD_START_SESSION CDROM_IOCTL_DVD(0x0400, FILE_READ_ACCESS)
#define CDROM_IOCTL_DVD_READ_KEY      CDROM_IOCTL_DVD(0x0401, FILE_READ_ACCESS)
#define CDROM_IOCTL_DVD_SEND_KEY      CDROM_IOCTL_DVD(0x0402, FILE_READ_ACCESS)
#define CDROM_IOCTL_DVD_END_SESSION   CDROM_IOCTL_DVD(0x0403, FILE_READ_ACCESS)
#define CDROM_DVD_DISK_KEY            0x80

/* DVD_COPY_PROTECT_KEY: its KeyData[0] is where the key lengths start */
typedef struct
{
   ULONG KeyLength;
   ULONG SessionId;
   ULONG KeyType;
   ULONG KeyFlags;
   union
   {
      HANDLE FileHandle;
      LARGE_INTEGER TitleOffset;
   } Parameters;
   UCHAR KeyData[8];
} cdrom_dvd_key_t;
#define CDROM_DVD_KEY_HEAD offsetof(cdrom_dvd_key_t, KeyData)
#endif

#if defined(__APPLE__)
#include <fcntl.h>
#include <errno.h>
#include <sys/ioctl.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/scsi/SCSITaskLib.h>
#include <IOKit/storage/IOCDMediaBSDClient.h>
#include <IOKit/storage/IOCDTypes.h>
/* kIOMainPortDefault superseded the now-deprecated kIOMasterPortDefault in the
 * macOS 12 / iOS 15 SDKs.  When the deployment target predates that, the new
 * symbol is unavailable, so fall back to the old name (which is not yet
 * deprecated for those targets).  Keeps the build warning-free on old SDKs and
 * on new SDKs targeting an older OS alike. */
#if (defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && __MAC_OS_X_VERSION_MIN_REQUIRED < 120000) || \
    (defined(__IPHONE_OS_VERSION_MIN_REQUIRED) && __IPHONE_OS_VERSION_MIN_REQUIRED < 150000)
#define kIOMainPortDefault kIOMasterPortDefault
#endif
#endif

#define CDROM_CUE_TRACK_BYTES 107
#define CDROM_MAX_SENSE_BYTES 16
#define CDROM_MAX_RETRIES 10
#define CDROM_MIN_BUFSIZE 9

typedef enum
{
   DIRECTION_NONE,
   DIRECTION_IN,
   DIRECTION_OUT
} CDROM_CMD_Direction;

void cdrom_lba_to_msf(unsigned lba, unsigned char *min, unsigned char *sec, unsigned char *frame)
{
   if (!min || !sec || !frame)
      return;

   *frame  = lba % 75;
   lba    /= 75;
   *sec    = lba % 60;
   lba    /= 60;
   *min    = lba;
}

unsigned cdrom_msf_to_lba(unsigned char min, unsigned char sec, unsigned char frame)
{
   return (min * 60 + sec) * 75 + frame;
}

void increment_msf(unsigned char *min, unsigned char *sec, unsigned char *frame)
{
   if (!min || !sec || !frame)
      return;

   *min   = (*frame == 74) ? (*sec < 59 ? *min : *min + 1) : *min;
   *sec   = (*frame == 74) ? (*sec < 59 ? (*sec + 1) : 0) : *sec;
   *frame = (*frame  < 74) ? (*frame + 1) : 0;
}

#ifdef CDROM_DEBUG
static void cdrom_print_sense_data(const unsigned char *s, size_t len)
{
   unsigned i;
   const char *sense_key_text = NULL;
   unsigned char key;
   unsigned char asc;
   unsigned char ascq;

   if (len < 16)
   {
      printf("[CDROM] Sense data buffer length too small.\n");
      fflush(stdout);
      return;
   }

   key  = s[2] & 0xF;
   asc  = s[12];
   ascq = s[13];

   printf("[CDROM] Sense Data: ");

   for (i = 0; i < MIN(len, 16); i++)
      printf("%02X ", s[i]);

   printf("\n");

   if (s[0] == 0x70)
      printf("[CDROM] CURRENT ERROR:\n");
   if (s[0] == 0x71)
      printf("[CDROM] DEFERRED ERROR:\n");

   switch (key)
   {
      case 0:
         sense_key_text = "NO SENSE";
         break;
      case 1:
         sense_key_text = "RECOVERED ERROR";
         break;
      case 2:
         sense_key_text = "NOT READY";
         break;
      case 3:
         sense_key_text = "MEDIUM ERROR";
         break;
      case 4:
         sense_key_text = "HARDWARE ERROR";
         break;
      case 5:
         sense_key_text = "ILLEGAL REQUEST";
         break;
      case 6:
         sense_key_text = "UNIT ATTENTION";
         break;
      case 7:
         sense_key_text = "DATA PROTECT";
         break;
      case 8:
         sense_key_text = "BLANK CHECK";
         break;
      case 9:
         sense_key_text = "VENDOR SPECIFIC";
         break;
      case 10:
         sense_key_text = "COPY ABORTED";
         break;
      case 11:
         sense_key_text = "ABORTED COMMAND";
         break;
      case 13:
         sense_key_text = "VOLUME OVERFLOW";
         break;
      case 14:
         sense_key_text = "MISCOMPARE";
         break;
   }

   printf("[CDROM] Sense Key: %02X (%s)\n", key, sense_key_text ? sense_key_text : "null");
   printf("[CDROM] ASC: %02X\n", asc);
   printf("[CDROM] ASCQ: %02X\n", ascq);

   switch (key)
   {
      case 2:
      {
         switch (asc)
         {
            case 4:
            {
               switch (ascq)
               {
                  case 1:
                     printf("[CDROM] Description: LOGICAL UNIT IS IN PROCESS OF BECOMING READY\n");
                     break;
                  default:
                     break;
               }

               break;
            }
            case 0x3a:
            {
               switch (ascq)
               {
                  case 0:
                     printf("[CDROM] Description: MEDIUM NOT PRESENT\n");
                     break;
                  case 3:
                     printf("[CDROM] Description: MEDIUM NOT PRESENT - LOADABLE\n");
                     break;
                  case 1:
                     printf("[CDROM] Description: MEDIUM NOT PRESENT - TRAY CLOSED\n");
                     break;
                  case 2:
                     printf("[CDROM] Description: MEDIUM NOT PRESENT - TRAY OPEN\n");
                     break;
                  default:
                     break;
               }

               break;
            }
            default:
               break;
         }
      }
      case 3:
      {
         if (asc == 0x11 && ascq == 0x5)
            printf("[CDROM] Description: L-EC UNCORRECTABLE ERROR\n");
         break;
      }
      case 5:
      {
         if (asc == 0x20 && ascq == 0)
            printf("[CDROM] Description: INVALID COMMAND OPERATION CODE\n");
         else if (asc == 0x24 && ascq == 0)
            printf("[CDROM] Description: INVALID FIELD IN CDB\n");
         else if (asc == 0x26 && ascq == 0)
            printf("[CDROM] Description: INVALID FIELD IN PARAMETER LIST\n");
         break;
      }
      case 6:
      {
         if (asc == 0x28 && ascq == 0)
            printf("[CDROM] Description: NOT READY TO READY CHANGE, MEDIUM MAY HAVE CHANGED\n");
         break;
      }
      default:
         break;
   }

   fflush(stdout);
}
#endif

#if defined(_WIN32) && !defined(_XBOX)
static int cdrom_send_command_win32(const libretro_vfs_implementation_file *stream, CDROM_CMD_Direction dir, void *buf, size_t len, unsigned char *cmd, size_t cmd_len, unsigned char *sense, size_t sense_len)
{
   DWORD ioctl_bytes;
   BOOL ioctl_rv;
#ifdef CDROM_DEBUG
   clock_t t                       = clock();
   const char *extra               = " ";
   static unsigned char last_min   = 0;
   static unsigned char last_sec   = 0;
   static unsigned char last_frame = 0;

   unsigned lba_cur = cdrom_msf_to_lba(last_min, last_sec, last_frame);
   unsigned lba_req = cdrom_msf_to_lba(cmd[3], cmd[4], cmd[5]);
#endif
   struct sptd_with_sense
   {
     SCSI_PASS_THROUGH_DIRECT s;
     UCHAR sense[128];
   } sptd;

   memset(&sptd, 0, sizeof(sptd));

   sptd.s.Length    = sizeof(sptd.s);
   sptd.s.CdbLength = cmd_len;

   switch (dir)
   {
      case DIRECTION_IN:
         sptd.s.DataIn = SCSI_IOCTL_DATA_IN;
         break;
      case DIRECTION_OUT:
         sptd.s.DataIn = SCSI_IOCTL_DATA_OUT;
         break;
      case DIRECTION_NONE:
      default:
         sptd.s.DataIn = SCSI_IOCTL_DATA_UNSPECIFIED;
         break;
   }

   sptd.s.TimeOutValue       = 5;
   sptd.s.DataBuffer         = buf;
   sptd.s.DataTransferLength = (ULONG)len;
   sptd.s.SenseInfoLength    = sizeof(sptd.sense);
   sptd.s.SenseInfoOffset    = offsetof(struct sptd_with_sense, sense);

   memcpy(sptd.s.Cdb, cmd, cmd_len);

   ioctl_rv = DeviceIoControl(stream->fh, IOCTL_SCSI_PASS_THROUGH_DIRECT, &sptd,
      sizeof(sptd), &sptd, sizeof(sptd), &ioctl_bytes, NULL);

#ifdef CDROM_DEBUG
   if (lba_req < lba_cur)
      extra = " BACKWARDS SECTOR READ";
   else if (lba_req > lba_cur)
      extra = " SKIPPED SECTOR READ";

   if (cmd[0] == 0xB9)
   {
      double time_taken = (double)(((clock() - t) * 1000) / CLOCKS_PER_SEC);
      printf("time taken %f ms for DT received length %ld of %" PRId64 " for %02d:%02d:%02d to %02d:%02d:%02d%s req %d cur %d cur_lba %d\n", time_taken, sptd.s.DataTransferLength, len, cmd[3], cmd[4], cmd[5], cmd[6], cmd[7], cmd[8], extra, lba_req, lba_cur, stream->cdrom ? stream->cdrom->cur_lba : 0);
      fflush(stdout);
   }

   last_min   = cmd[3];
   last_sec   = cmd[4];
   last_frame = cmd[5];
   increment_msf(&last_min, &last_sec, &last_frame);
#endif

   if (sense && sense_len)
      memcpy(sense, sptd.sense, sense_len < sizeof(sptd.sense)
            ? sense_len : sizeof(sptd.sense));

   if (!ioctl_rv || sptd.s.ScsiStatus != 0
         || (sptd.s.DataTransferLength != len
            && (cmd[0] == 0x28 || cmd[0] == 0xB9 || cmd[0] == 0xBE
               || cmd[0] == 0x25 || cmd[0] == 0xa3 || cmd[0] == 0xa4 || cmd[0] == 0xad
               || (cmd[0] == 0x46 && len == 8))))
      return 1;

   return 0;
}
#endif

#if defined(__linux__) && !defined(ANDROID)
static int cdrom_send_command_linux(int fd, CDROM_CMD_Direction dir, void *buf, size_t len, unsigned char *cmd, size_t cmd_len, unsigned char *sense, size_t sense_len)
{
   int rv;
   sg_io_hdr_t sgio = {0};

   switch (dir)
   {
      case DIRECTION_IN:
         sgio.dxfer_direction = SG_DXFER_FROM_DEV;
         break;
      case DIRECTION_OUT:
         sgio.dxfer_direction = SG_DXFER_TO_DEV;
         break;
      case DIRECTION_NONE:
      default:
         sgio.dxfer_direction = SG_DXFER_NONE;
         break;
   }

   sgio.interface_id = 'S';
   sgio.cmd_len      = cmd_len;
   sgio.cmdp         = cmd;
   sgio.dxferp       = buf;
   sgio.dxfer_len    = (unsigned)len;
   sgio.sbp          = sense;
   sgio.mx_sb_len    = sense_len;
   sgio.timeout      = 5000;

   rv = ioctl(fd, SG_IO, &sgio);

   if (rv == -1 || (sgio.info & SG_INFO_CHECK) || (sgio.resid != 0
            && (cmd[0] == 0x28 || cmd[0] == 0xB9 || cmd[0] == 0xBE
               || cmd[0] == 0x25 || cmd[0] == 0xa3 || cmd[0] == 0xa4 || cmd[0] == 0xad
               || (cmd[0] == 0x46 && len == 8)))
         || sgio.status || sgio.host_status || sgio.driver_status)
      return 1;

   return 0;
}
#endif

#if defined(__APPLE__)
/* macOS exposes no raw SCSI pass-through for consumer optical drives,
 * so there is no cdrom_send_command_macos analogous to the linux/win32
 * ones: dispatch by CDB opcode to either the curated MMC plug-in
 * (metadata) or a DKIOC ioctl on /dev/rdiskN (sector reads, speed).
 * Unmappable CDBs return illegal-request, never a synthetic success. */
static int cdrom_send_command_macos(libretro_vfs_implementation_file *stream,
      CDROM_CMD_Direction dir, void *buf, size_t len,
      unsigned char *cmd, size_t cmd_len,
      unsigned char *sense, size_t sense_len)
{
   MMCDeviceInterface **mmc = (MMCDeviceInterface **)stream->iokit_mmc;
   SCSITaskStatus       ts  = kSCSITaskStatus_GOOD;
   SCSI_Sense_Data      ss  = {0};
   IOReturn             r   = kIOReturnSuccess;

   switch (cmd[0])
   {
      case 0x00: /* TEST UNIT READY */
         if (!mmc) return 1;
         r = (*mmc)->TestUnitReady(mmc, &ts, &ss);
         break;

      case 0x12: /* INQUIRY (standard page only) */
         if (!mmc || !buf) return 1;
         r = (*mmc)->Inquiry(mmc,
               (SCSICmd_INQUIRY_StandardData *)buf,
               (UInt32)(len > 36 ? 36 : len),
               &ts, &ss);
         break;

      case 0x43: /* READ TOC / PMA / ATIP */
         if (!mmc || !buf) return 1;
         r = (*mmc)->ReadTableOfContents(mmc,
               (cmd[1] >> 1) & 0x1                   /* MSF       */,
               cmd[2] & 0x0F                         /* FORMAT    */,
               cmd[6]                                /* TRACK/SES */,
               buf, (SCSICmdField2Byte)len, &ts, &ss);
         break;

      case 0x46: /* GET CONFIGURATION */
         if (!mmc || !buf) return 1;
         r = (*mmc)->GetConfiguration(mmc,
               cmd[1] & 0x03                         /* RT        */,
               (SCSICmdField2Byte)(((unsigned)cmd[2] << 8) | cmd[3]),
               buf, (SCSICmdField2Byte)len, &ts, &ss);
         break;

      case 0x52: /* READ TRACK INFORMATION */
         if (!mmc || !buf) return 1;
         r = (*mmc)->ReadTrackInformation(mmc,
               cmd[1] & 0x03                         /* ADDR TYPE */,
               ((UInt32)cmd[2] << 24) | ((UInt32)cmd[3] << 16)
                  | ((UInt32)cmd[4] << 8) | (UInt32)cmd[5],
               buf, (SCSICmdField2Byte)len, &ts, &ss);
         break;

      case 0x5A: /* MODE SENSE(10) */
         if (!mmc || !buf) return 1;
         r = (*mmc)->ModeSense10(mmc,
               (cmd[1] >> 4) & 0x1                   /* LLBAA     */,
               (cmd[1] >> 3) & 0x1                   /* DBD       */,
               (cmd[2] >> 6) & 0x3                   /* PC        */,
               cmd[2] & 0x3F                         /* PAGE_CODE */,
               buf, (SCSICmdField2Byte)len, &ts, &ss);
         break;

      case 0xBB: /* SET CD SPEED -> DKIOCCDSETSPEED */
         {
            UInt32   spd_be = ((UInt32)cmd[2] << 24) | ((UInt32)cmd[3] << 16)
                            | ((UInt32)cmd[4] << 8)  |  (UInt32)cmd[5];
            uint16_t spd    = spd_be > 0xFFFF ? 0xFFFF : (uint16_t)spd_be;
            if (stream->fd < 0) return 1;
            return ioctl(stream->fd, DKIOCCDSETSPEED, &spd) == 0 ? 0 : 1;
         }

      /* The shared dispatcher normalizes both opcodes to a start MSF
       * in cmd[3..5] and calls this once per sector. */
      case 0xB9: /* READ CD MSF */
      case 0xBE: /* READ CD -> DKIOCCDREAD */
         {
            dk_cd_read_t arg     = {0};
            UInt8        fmt     = cmd[9];
            UInt8        sub_sel = cmd[10] & 0x07;
            UInt8        sec_t   = (cmd[1] >> 2) & 0x07;
            unsigned     lba;
            UInt8        area    = 0;

            if (stream->fd < 0 || !buf) return 1;

            /* cmd[3..5] is the starting MSF for this iteration. */
            lba = cdrom_msf_to_lba(cmd[3], cmd[4], cmd[5]);
            if (lba < 150) return 1;
            lba -= 150;

            if (fmt & 0x80) area |= kCDSectorAreaSync;
            switch ((fmt >> 5) & 0x3)
            {
               case 1: area |= kCDSectorAreaHeader;                              break;
               case 2: area |= kCDSectorAreaSubHeader;                           break;
               case 3: area |= kCDSectorAreaHeader | kCDSectorAreaSubHeader;     break;
            }
            if (fmt & 0x10)        area |= kCDSectorAreaUser;
            if (fmt & 0x08)        area |= kCDSectorAreaAuxiliary;
            if ((fmt >> 1) & 0x03) area |= kCDSectorAreaErrorFlags;

            switch (sub_sel)
            {
               case 1: area |= kCDSectorAreaSubChannel;  break;
               case 2: area |= kCDSectorAreaSubChannelQ; break;
            }

            switch (sec_t)
            {
               case 1:  arg.sectorType = kCDSectorTypeCDDA;       break;
               case 2:  arg.sectorType = kCDSectorTypeMode1;      break;
               case 3:  arg.sectorType = kCDSectorTypeMode2;      break;
               case 4:  arg.sectorType = kCDSectorTypeMode2Form1; break;
               case 5:  arg.sectorType = kCDSectorTypeMode2Form2; break;
               default: arg.sectorType = kCDSectorTypeUnknown;    break;
            }

            arg.offset       = (uint64_t)lba * 2352;
            arg.sectorArea   = area;
            arg.bufferLength = (uint32_t)len;
            arg.buffer       = buf;

            if (ioctl(stream->fd, DKIOCCDREAD, &arg) != 0)
            {
               /* Synthesize a medium-error sense so the outer dispatcher
                * recognizes this as retryable. */
               if (sense && sense_len >= 14)
               {
                  memset(sense, 0, sense_len);
                  sense[0]  = 0x70; /* current error               */
                  sense[2]  = 0x03; /* MEDIUM ERROR                */
                  sense[7]  = 6;    /* bytes through ASC/ASCQ      */
                  sense[12] = 0x11; /* UNRECOVERED READ            */
               }
               return 1;
            }
            return 0;
         }

      default:
         /* Unhandled CDB: synthesize an ILLEGAL REQUEST sense so the
          * outer dispatcher reports failure without retrying. */
         if (sense && sense_len >= 14)
         {
            memset(sense, 0, sense_len);
            sense[0]  = 0x70;
            sense[2]  = 0x05; /* ILLEGAL REQUEST                   */
            sense[7]  = 6;    /* bytes through ASC/ASCQ             */
            sense[12] = 0x20; /* INVALID COMMAND OPERATION CODE    */
         }
         return 1;
   }

   /* MMC paths converge here. */
   if (r != kIOReturnSuccess || ts != kSCSITaskStatus_GOOD)
   {
      if (ts == kSCSITaskStatus_CHECK_CONDITION && sense && sense_len)
         memcpy(sense, &ss,
                sense_len < sizeof(ss) ? sense_len : sizeof(ss));
      return 1;
   }
   (void)dir; (void)cmd_len;
   return 0;
}

/* The classes that actually publish a usable user client on macOS.
 * IOSCSIPeripheralDeviceType05 is unregistered/unmatched on modern
 * macOS; the MMC user client is vended one level down by these
 * media-kind-specific service classes. */
static const char *cdrom_macos_service_classes[] =
{
   "IODVDServices",
   "IOCompactDiscServices",
   "IOBDServices",
   "IOAuthoringServices"
};

/* Recursively walk the IOService subtree for the first whole-disk
 * IOMedia and return its BSD name (e.g. "disk28"). */
static bool cdrom_macos_find_bsd(io_service_t parent,
      char *bsd, size_t bsd_len)
{
   io_iterator_t iter  = IO_OBJECT_NULL;
   io_service_t  child;
   bool          found = false;

   if (IORegistryEntryCreateIterator(parent, kIOServicePlane,
            kIORegistryIterateRecursively, &iter) != KERN_SUCCESS)
      return false;

   while ((child = IOIteratorNext(iter)) != IO_OBJECT_NULL)
   {
      if (!found && IOObjectConformsTo(child, "IOMedia"))
      {
         CFTypeRef whole = IORegistryEntryCreateCFProperty(child,
               CFSTR("Whole"), NULL, 0);
         if (     whole
               && CFGetTypeID(whole) == CFBooleanGetTypeID()
               && CFBooleanGetValue((CFBooleanRef)whole))
         {
            CFTypeRef name = IORegistryEntryCreateCFProperty(child,
                  CFSTR(kIOBSDNameKey), NULL, 0);
            if (     name
                  && CFGetTypeID(name) == CFStringGetTypeID()
                  && CFStringGetCString((CFStringRef)name,
                     bsd, bsd_len, kCFStringEncodingUTF8))
               found = true;
            if (name)
               CFRelease(name);
         }
         if (whole)
            CFRelease(whole);
      }
      IOObjectRelease(child);
   }
   IOObjectRelease(iter);
   return found;
}

/* Return the io_service_t for the index-th optical drive in a stable
 * ordering (same ordering cdrom_visit_available_drives uses).  Caller
 * releases the returned service. */
static io_service_t cdrom_macos_service_at(int index,
      char *bsd, size_t bsd_len)
{
   size_t ci;
   int    seen = 0;

   for (ci = 0; ci < sizeof(cdrom_macos_service_classes)
                   / sizeof(cdrom_macos_service_classes[0]); ci++)
   {
      CFMutableDictionaryRef match;
      io_iterator_t          iter = IO_OBJECT_NULL;
      io_service_t           svc;

      match = IOServiceMatching(cdrom_macos_service_classes[ci]);
      if (!match)
         continue;
      if (IOServiceGetMatchingServices(kIOMainPortDefault, match, &iter)
            != KERN_SUCCESS)
         continue;

      while ((svc = IOIteratorNext(iter)) != IO_OBJECT_NULL)
      {
         if (seen == index)
         {
            if (bsd && bsd_len)
               cdrom_macos_find_bsd(svc, bsd, bsd_len);
            IOObjectRelease(iter);
            return svc;
         }
         seen++;
         IOObjectRelease(svc);
      }
      IOObjectRelease(iter);
   }
   return IO_OBJECT_NULL;
}

int cdrom_macos_open(int index, void **out_plugin, void **out_mmc, int *out_fd)
{
   IOCFPlugInInterface **plugin = NULL;
   MMCDeviceInterface  **mmc    = NULL;
   io_service_t          svc;
   SInt32                score  = 0;
   IOReturn              r;
   HRESULT               hr;
   char                  bsd[64] = {0};

   /* out_plugin and out_mmc are required: the plug-in must be handed
    * back so it outlives the MMC interface (destroying it tears down
    * the IPC connection the interface depends on). */
   if (!out_plugin || !out_mmc)
      return 1;
   *out_plugin = NULL;
   *out_mmc    = NULL;
   if (out_fd)
      *out_fd = -1;

   svc = cdrom_macos_service_at(index, bsd, sizeof(bsd));
   if (svc == IO_OBJECT_NULL)
      return 1;

   r = IOCreatePlugInInterfaceForService(svc,
         kIOMMCDeviceUserClientTypeID,
         kIOCFPlugInInterfaceID,
         &plugin, &score);
   IOObjectRelease(svc);
   if (r != kIOReturnSuccess || !plugin)
      return 1;

   hr = (*plugin)->QueryInterface(plugin,
         CFUUIDGetUUIDBytes(kIOMMCDeviceInterfaceID),
         (LPVOID *)&mmc);
   if (hr != S_OK || !mmc)
   {
      IODestroyPlugInInterface(plugin);
      return 1;
   }

   if (out_fd)
   {
      char rdev[80];
      int  fd;
      if (!*bsd)
      {
         (*mmc)->Release(mmc);
         IODestroyPlugInInterface(plugin);
         return 1;
      }
      snprintf(rdev, sizeof(rdev), "/dev/r%s", bsd);
      fd = open(rdev, O_RDONLY);
      if (fd < 0)
      {
         (*mmc)->Release(mmc);
         IODestroyPlugInInterface(plugin);
         return 1;
      }
      *out_fd = fd;
   }

   *out_plugin = plugin;
   *out_mmc    = mmc;
   return 0;
}

void cdrom_macos_close(void *plugin, void *mmc, int fd)
{
   /* Order matters: release the queried interface before destroying
    * the plug-in that owns the IPC connection. */
   if (mmc)
      (*(MMCDeviceInterface **)mmc)->Release((MMCDeviceInterface **)mmc);
   if (plugin)
      IODestroyPlugInInterface((IOCFPlugInInterface **)plugin);
   if (fd >= 0)
      close(fd);
}
#endif

/* Preserve bound geometry until close, but never reuse it after an observed
 * medium change/removal or device reset. Probes without geometry may retry.
 * A drive tells it once, to whoever asks next: what is kept of the disc for
 * the drive's other handles is given up too. */
static bool cdrom_observe_media_change(libretro_vfs_implementation_file *stream,
      const unsigned char *sense)
{
   unsigned key, asc;
   unsigned response = sense[0] & 0x7f;
   if (!stream || !stream->cdrom)
      return false;
   if ((response == 0x70 || response == 0x71) && sense[7] >= 5)
   {
      key = sense[2] & 0xf;
      asc = sense[12];
   }
   else if (response == 0x72 || response == 0x73)
   {
      key = sense[1] & 0xf;
      asc = sense[2];
   }
   else
      return false;
   if (!((key == 6 && (asc == 0x28 || asc == 0x29))
            || (key == 2 && asc == 0x3a)))
      return false;
   retro_vfs_cdrom_disc_changed(stream->cdrom->drive);
   if (!stream->cdrom->logical_blocks
         && (!stream->cdrom->toc || !stream->cdrom->toc->num_tracks))
      return false;
   stream->cdrom->media_changed = true;
   stream->cdrom->last_frame_valid = false;
   stream->cdrom->io_error = true;
   return true;
}

static int cdrom_send_command(libretro_vfs_implementation_file *stream, CDROM_CMD_Direction dir,
      void *s, size_t len, unsigned char *cmd, size_t cmd_len, size_t skip)
{
   int i, rv = 0;
   int frames = 1;
   unsigned char *xfer_buf     = NULL;
   unsigned char *xfer_buf_pos = xfer_buf;
   unsigned char sense[CDROM_MAX_SENSE_BYTES] = {0};
   unsigned char retries_left  = CDROM_MAX_RETRIES;
   size_t padded_req_bytes;
   size_t allocation_bytes;
   size_t copied_bytes         = 0;
   bool read_cd                = false;

   if (!cmd || cmd_len == 0 || cmd_len < CDROM_MIN_BUFSIZE)
      return 1;
   if (len > SIZE_MAX - skip)
      return 1;

   if (cmd[0] == 0xBE || cmd[0] == 0xB9)
   {
      size_t count;
      if (stream && stream->cdrom && stream->cdrom->media_changed)
         return 1;
      if (dir != DIRECTION_IN || skip >= 2352)
         return 1;
      if (!len)
         return 0;
      count = (len + skip) / 2352 + ((len + skip) % 2352 != 0);
      if (count > INT_MAX || count > SIZE_MAX / 2352)
         return 1;
      frames = (int)count;
      padded_req_bytes = (size_t)2352 * count;
      read_cd = true;
      /* these will be incremented below */
      cmd[6] = cmd[3];
      cmd[7] = cmd[4];
      cmd[8] = cmd[5];
   }
   else
   {
      padded_req_bytes = len + skip;
   }

   /* A complete cache hit needs neither transport nor staging, including
    * unaligned and partial destinations. The sector remains handle-owned. */
   if (read_cd && frames == 1 && s && stream && stream->cdrom
         && stream->cdrom->last_frame_valid
         && cdrom_msf_to_lba(cmd[3], cmd[4], cmd[5])
            == stream->cdrom->last_frame_lba)
   {
      memmove(s, stream->cdrom->last_frame + skip, len);
      increment_msf(&cmd[6], &cmd[7], &cmd[8]);
      return 0;
   }

   allocation_bytes = padded_req_bytes;
   if (!read_cd)
   {
      xfer_buf = (unsigned char*)memalign_alloc(4096, allocation_bytes);
      if (!xfer_buf)
         return 1;
      memset(xfer_buf, 0, allocation_bytes);
      if (dir == DIRECTION_OUT && s && len)
         memcpy(xfer_buf + skip, s, len);
   }
   xfer_buf_pos = xfer_buf;
#ifdef CDROM_DEBUG
   printf("Number of frames to read: %d\n", frames);
   fflush(stdout);
#endif
   for (i = 0; i < frames; i++)
   {
      size_t request_len = padded_req_bytes;
      size_t copy_len = request_len;
      bool direct_sector = false;

      if (read_cd)
      {
         unsigned lba_req = 0;

         request_len = 2352;
         copy_len = request_len;

         increment_msf(&cmd[6], &cmd[7], &cmd[8]);

         if (i > 0)
         {
            skip = 0;
            increment_msf(&cmd[3], &cmd[4], &cmd[5]);
         }
         else
         {
            if (skip)
               copy_len -= skip;
         }

         if (i == frames - 1)
         {
            copy_len = len - copied_bytes;
         }

         lba_req = cdrom_msf_to_lba(cmd[3], cmd[4], cmd[5]);
         if (s && stream->cdrom && stream->cdrom->last_frame_valid
               && lba_req == stream->cdrom->last_frame_lba)
         {
            memmove((unsigned char*)s + copied_bytes,
                  stream->cdrom->last_frame + skip, copy_len);
            copied_bytes += copy_len;
            continue;
         }
         direct_sector = s && !skip && copy_len == 2352
            && (((uintptr_t)s + copied_bytes) & 4095) == 0;
         if (!direct_sector)
         {
            if (!xfer_buf)
               xfer_buf = (unsigned char*)memalign_alloc(4096, 2352);
            if (!xfer_buf)
            {
               rv = 1;
               break;
            }
            memset(xfer_buf, 0, 2352);
         }
         xfer_buf_pos = direct_sector ? (unsigned char*)s + copied_bytes
            : xfer_buf;
      }

#ifdef CDROM_DEBUG
      {
         unsigned j;

         printf("[CDROM] Send Command: ");

         for (j = 0; j < cmd_len / sizeof(*cmd); j++)
         {
            printf("%02X ", cmd[j]);
         }

         if (len)
            printf("(buffer of size %" PRId64 " with skip bytes %" PRId64 " padded to %" PRId64 "), frame %d\n", len, skip, padded_req_bytes, i);
         else
            printf("\n");

         fflush(stdout);
      }
#endif

retry:
#if defined(__linux__) && !defined(ANDROID)
      if (!cdrom_send_command_linux(fileno(stream->fp), dir, xfer_buf_pos, request_len, cmd, cmd_len, sense, sizeof(sense)))
#elif defined(_WIN32) && !defined(_XBOX)
      if (!cdrom_send_command_win32(stream, dir, xfer_buf_pos, request_len, cmd, cmd_len, sense, sizeof(sense)))
#elif defined(__APPLE__)
      if (!cdrom_send_command_macos(stream, dir, xfer_buf_pos, request_len, cmd, cmd_len, sense, sizeof(sense)))
#endif
      {
         rv = 0;

         if (s && dir == DIRECTION_IN)
         {
#if 0
            printf("offsetting %" PRId64 " from buf, copying at xfer_buf offset %" PRId64 ", copying %" PRId64 " bytes\n", copied_bytes, (xfer_buf_pos + skip) - xfer_buf, copy_len);
            fflush(stdout);
#endif
            if (!direct_sector)
               memcpy((char*)s + copied_bytes, xfer_buf_pos + skip, copy_len);
            copied_bytes += copy_len;

            /* The sector cache only exists on cdrom:// handles. The
             * raw device scan (cdrom_visit_available_drives and
             * friends) sends INQUIRY through a plain filestream open
             * of /dev/sg* or \\.\X:, where stream->cdrom is NULL. */
            if (stream->cdrom)
            {
               if (read_cd && request_len >= 2352)
               {
                  unsigned frame_end = cdrom_msf_to_lba(cmd[6], cmd[7], cmd[8]);

                  /* cache the last received frame */
                  if (stream->cdrom->last_frame != xfer_buf_pos)
                     memcpy(stream->cdrom->last_frame, xfer_buf_pos, sizeof(stream->cdrom->last_frame));
                  stream->cdrom->last_frame_valid = true;
                  /* the ending frame is never actually read, so what we really just read is the one right before that */
                  stream->cdrom->last_frame_lba = frame_end - 1;
               }
               else if (!read_cd)
                  stream->cdrom->last_frame_valid = false;
            }

#if 0
            printf("Frame %d, adding %" PRId64 " to buf_pos, is now %" PRId64 ". skip is %" PRId64 "\n", i, request_len, (xfer_buf_pos + request_len) - xfer_buf, skip);
            fflush(stdout);
#endif
            if (!read_cd)
               xfer_buf_pos += request_len;
         }
      }
      else
      {
         if (cdrom_observe_media_change(stream, sense))
         {
            rv = 1;
            break;
         }
#ifdef CDROM_DEBUG
         cdrom_print_sense_data(sense, sizeof(sense));
#endif

         /* INQUIRY/TEST/SENSE should never fail, don't retry. */
         /* READ ATIP seems to fail outright on some drives with pressed discs, skip retries. */
         if (cmd[0] != 0x0 && cmd[0] != 0x12 && cmd[0] != 0x5A && !(cmd[0] == 0x43 && cmd[2] == 0x4))
         {
            unsigned char key = sense[2] & 0xF;

            switch (key)
            {
               case 0:
               case 2:
               case 3:
               case 4:
               case 6:
                  if (retries_left)
                  {
   #ifdef CDROM_DEBUG
                     printf("[CDROM] Read Retry...\n");
                     fflush(stdout);
   #endif
                     retries_left--;
                      retro_sleep(1000);
                     goto retry;
                  }
                  else
                  {
                     rv = 1;
   #ifdef CDROM_DEBUG
                     printf("[CDROM] Read retries failed, giving up.\n");
                     fflush(stdout);
   #endif
                  }

                  break;
               default:
                  break;
            }
         }

         rv = 1;
         break;
      }
   }

   if (xfer_buf)
      memalign_free(xfer_buf);
   return rv;
}

static const char *cdrom_get_profile(unsigned short profile)
{
   switch (profile)
   {
      case 2:
         return "Removable disk";
      case 8:
         return "CD-ROM";
      case 9:
         return "CD-R";
      case 0xA:
         return "CD-RW";
      case 0x10:
         return "DVD-ROM";
      case 0x11:
         return "DVD-R Sequential Recording";
      case 0x12:
         return "DVD-RAM";
      case 0x13:
         return "DVD-RW Restricted Overwrite";
      case 0x14:
         return "DVD-RW Sequential recording";
      case 0x15:
         return "DVD-R Dual Layer Sequential Recording";
      case 0x16:
         return "DVD-R Dual Layer Jump Recording";
      case 0x17:
         return "DVD-RW Dual Layer";
      case 0x1A:
         return "DVD+RW";
      case 0x1B:
         return "DVD+R";
      case 0x2A:
         return "DVD+RW Dual Layer";
      case 0x2B:
         return "DVD+R Dual Layer";
      case 0x40:
         return "BD-ROM";
      case 0x41:
         return "BD-R SRM";
      case 0x42:
         return "BD-R RRM";
      case 0x43:
         return "BD-RE";
      case 0x50:
         return "HD DVD-ROM";
      case 0x51:
         return "HD DVD-R";
      case 0x52:
         return "HD DVD-RAM";
      case 0x53:
         return "HD DVD-RW";
      case 0x58:
         return "HD DVD-R Dual Layer";
      case 0x5A:
         return "HD DVD-RW Dual Layer";
      default:
         break;
   }

   return "Unknown";
}

/* TODO/FIXME - sense never used here? */
int cdrom_get_sense(libretro_vfs_implementation_file *stream, unsigned char *sense, size_t len)
{
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x3, 0, 0, 0, 0xFC, 0};
   unsigned char buf[0xFC] = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] get sense data status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return 1;

#ifdef CDROM_DEBUG
   cdrom_print_sense_data(buf, sizeof(buf));
#endif

   return 0;
}

void cdrom_get_current_config_random_readable(libretro_vfs_implementation_file *stream)
{
   unsigned char cdb[] = {0x46, 0x2, 0, 0x10, 0, 0, 0, 0, 0x14, 0};
   unsigned char buf[0x14] = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);
   int i;

   printf("[CDROM] get current config random readable status code %d\n", rv);

   if (rv)
      return;

   printf("[CDROM] Feature Header: ");

   for (i = 0; i < 8; i++)
   {
      printf("%02X ", buf[i]);
   }

   printf("\n");

   printf("[CDROM] Random Readable Feature Descriptor: ");

   for (i = 0; i < 12; i++)
   {
      printf("%02X ", buf[8 + i]);
   }

   printf("\n");

   printf("[CDROM] Supported commands: READ CAPACITY, READ (10)\n");
}

void cdrom_get_current_config_multiread(libretro_vfs_implementation_file *stream)
{
   unsigned char cdb[] = {0x46, 0x2, 0, 0x1D, 0, 0, 0, 0, 0xC, 0};
   unsigned char buf[0xC] = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);
   int i;

   printf("[CDROM] get current config multi-read status code %d\n", rv);

   if (rv)
      return;

   printf("[CDROM] Feature Header: ");

   for (i = 0; i < 8; i++)
   {
      printf("%02X ", buf[i]);
   }

   printf("\n");

   printf("[CDROM] Multi-Read Feature Descriptor: ");

   for (i = 0; i < 4; i++)
   {
      printf("%02X ", buf[8 + i]);
   }

   printf("\n");

   printf("[CDROM] Supported commands: READ (10), READ CD, READ DISC INFORMATION, READ TRACK INFORMATION\n");
}

void cdrom_get_current_config_cdread(libretro_vfs_implementation_file *stream)
{
   unsigned char cdb[] = {0x46, 0x2, 0, 0x1E, 0, 0, 0, 0, 0x10, 0};
   unsigned char buf[0x10] = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);
   int i;

   printf("[CDROM] get current config cd read status code %d\n", rv);

   if (rv)
      return;

   printf("[CDROM] Feature Header: ");

   for (i = 0; i < 8; i++)
   {
      printf("%02X ", buf[i]);
   }

   printf("\n");

   printf("[CDROM] CD Read Feature Descriptor: ");

   for (i = 0; i < 8; i++)
   {
      printf("%02X ", buf[8 + i]);
   }

   if (buf[8 + 2] & 1)
      printf("(current)\n");

   printf("[CDROM] Supported commands: READ CD, READ CD MSF, READ TOC/PMA/ATIP\n");
}

void cdrom_get_current_config_profiles(libretro_vfs_implementation_file *stream)
{
   /* The feature header, the descriptor's own four bytes and the at
    * most 255 its length byte can announce */
   unsigned char cdb[] = {0x46, 0x2, 0, 0x0, 0, 0, 0, 0x01, 0x0C, 0};
   unsigned char buf[0x10C] = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);
   int i;

   printf("[CDROM] get current config profiles status code %d\n", rv);

   if (rv)
      return;

   printf("[CDROM] Feature Header: ");

   for (i = 0; i < 8; i++)
   {
      printf("%02X ", buf[i]);
   }

   printf("\n");

   printf("[CDROM] Profile List Descriptor: ");

   for (i = 0; i < 4; i++)
   {
      printf("%02X ", buf[8 + i]);
   }

   printf("\n");

   printf("[CDROM] Number of profiles: %u\n", buf[8 + 3] / 4);

   for (i = 0; i < buf[8 + 3] / 4; i++)
   {
      unsigned short profile = (buf[8 + (4 * (i + 1))] << 8) | buf[8 + (4 * (i + 1)) + 1];

      printf("[CDROM] Profile Number: %04X (%s) ", profile, cdrom_get_profile(profile));

      if (buf[8 + (4 * (i + 1)) + 2] & 1)
         printf("(current)\n");
      else
         printf("\n");
   }
}

void cdrom_get_current_config_core(libretro_vfs_implementation_file *stream)
{
   unsigned char cdb[] = {0x46, 0x2, 0, 0x1, 0, 0, 0, 0, 0x14, 0};
   unsigned char buf[20] = {0};
   unsigned intf_std = 0;
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);
   int i;
   const char *intf_std_name = "Unknown";

   printf("[CDROM] get current config core status code %d\n", rv);

   if (rv)
      return;

   printf("[CDROM] Feature Header: ");

   for (i = 0; i < 8; i++)
   {
      printf("%02X ", buf[i]);
   }

   printf("\n");

   if (buf[6] == 0 && buf[7] == 8)
      printf("[CDROM] Current Profile: CD-ROM\n");
   else
      printf("[CDROM] Current Profile: %02X%02X\n", buf[6], buf[7]);

   printf("[CDROM] Core Feature Descriptor: ");

   for (i = 0; i < 12; i++)
   {
      printf("%02X ", buf[8 + i]);
   }

   printf("\n");

   intf_std = buf[8 + 4] << 24 | buf[8 + 5] << 16 | buf[8 + 6] << 8 | buf[8 + 7];

   switch (intf_std)
   {
      case 0:
         intf_std_name = "Unspecified";
         break;
      case 1:
         intf_std_name = "SCSI Family";
         break;
      case 2:
         intf_std_name = "ATAPI";
         break;
      case 7:
         intf_std_name = "Serial ATAPI";
         break;
      case 8:
         intf_std_name = "USB";
         break;
      default:
         break;
   }

   printf("[CDROM] Physical Interface Standard: %u (%s)\n", intf_std, intf_std_name);
}

int cdrom_read_subq(libretro_vfs_implementation_file *stream, unsigned char *s, size_t len)
{
   /* MMC Command: READ TOC/PMA/ATIP */
   unsigned char cdb[] = {0x43, 0x2, 0x2, 0, 0, 0, 0x1, 0x9, 0x30, 0};
#ifdef CDROM_DEBUG
   unsigned short data_len = 0;
   unsigned char first_session = 0;
   unsigned char last_session = 0;
   size_t max_entries = 0;
   size_t num_entries = 0;
   size_t i;
#endif
   int rv;

   if (!s)
      return 1;

   rv = cdrom_send_command(stream, DIRECTION_IN, s, len, cdb, sizeof(cdb), 0);

   if (rv)
     return 1;

#ifdef CDROM_DEBUG
   if (len < 4)
      return 0;

   data_len      = s[0] << 8 | s[1];
   first_session = s[2];
   last_session  = s[3];

   printf("[CDROM] Data Length: %d\n", data_len);
   printf("[CDROM] First Session: %d\n", first_session);
   printf("[CDROM] Last Session: %d\n", last_session);

   /* data_len comes off the wire; never let it walk the parse past
    * the caller's buffer. */
   max_entries = (len - 4) / 11;
   if (data_len >= 2)
      num_entries = (size_t)(data_len - 2) / 11;
   if (num_entries > max_entries)
      num_entries = max_entries;

   for (i = 0; i < num_entries; i++)
   {
      unsigned char session_num = s[4 + (i * 11) + 0];
      unsigned char adr         = (s[4 + (i * 11) + 1] >> 4) & 0xF;
#if 0
      unsigned char control     = s[4 + (i * 11) + 1] & 0xF;
#endif
      unsigned char tno         = s[4 + (i * 11) + 2];
      unsigned char point       = s[4 + (i * 11) + 3];
      unsigned char pmin        = s[4 + (i * 11) + 8];
      unsigned char psec        = s[4 + (i * 11) + 9];
      unsigned char pframe      = s[4 + (i * 11) + 10];

      /*printf("i %d control %d adr %d tno %d point %d: ", i, control, adr, tno, point);*/
      /* why is control always 0? */

      if (/*(control == 4 || control == 6) && */adr == 1 && tno == 0 && point >= 1 && point <= 99)
      {
         printf("[CDROM] - Session#: %d TNO %d POINT %d ", session_num, tno, point);
         printf("Track start time: (aMSF %02u:%02u:%02u) ", (unsigned)pmin, (unsigned)psec, (unsigned)pframe);
      }
      else if (/*(control == 4 || control == 6) && */adr == 1 && tno == 0 && point == 0xA0)
      {
         printf("[CDROM] - Session#: %d TNO %d POINT %d ", session_num, tno, point);
         printf("First Track Number: %d ", pmin);
         printf("Disc Type: %d ", psec);
      }
      else if (/*(control == 4 || control == 6) && */adr == 1 && tno == 0 && point == 0xA1)
      {
         printf("[CDROM] - Session#: %d TNO %d POINT %d ", session_num, tno, point);
         printf("Last Track Number: %d ", pmin);
      }
      else if (/*(control == 4 || control == 6) && */adr == 1 && tno == 0 && point == 0xA2)
      {
         printf("[CDROM] - Session#: %d TNO %d POINT %d ", session_num, tno, point);
         printf("Lead-out start time: (aMSF %02u:%02u:%02u) ", (unsigned)pmin, (unsigned)psec, (unsigned)pframe);
      }

      printf("\n");
   }

   fflush(stdout);
#endif
   return 0;
}

static int cdrom_read_track_info(libretro_vfs_implementation_file *stream, unsigned char track, cdrom_toc_t *toc)
{
   /* MMC Command: READ TRACK INFORMATION */
   unsigned char cdb[] = {0x52, 0x1, 0, 0, 0, 0, 0, 0x1, 0x80, 0};
   unsigned char buf[384] = {0};
   unsigned lba = 0;
   unsigned track_size = 0;
   int rv;
   unsigned pregap_lba_len;
   int64_t absolute_start;

   cdb[5] = track;

   if ((rv = cdrom_send_command(stream, DIRECTION_IN, buf,
         sizeof(buf), cdb, sizeof(cdb), 0)))
     return 1;

   if ((((unsigned)buf[0] << 8) | buf[1]) < 26)
      return 1;

   memcpy(&lba, buf + 8, 4);
   memcpy(&track_size, buf + 24, 4);

   lba = swap_if_little32(lba);
   track_size = swap_if_little32(track_size);

   /* TOC addresses are absolute MSF frames; track info uses device LBAs. */
   absolute_start = (int64_t)(int32_t)lba + 150;
   if (absolute_start < 0 || absolute_start > UINT32_MAX
         || (uint64_t)absolute_start > toc->track[track - 1].lba)
      return 1;
   toc->track[track - 1].lba_start = (unsigned)absolute_start;
   toc->track[track - 1].track_size = track_size;

   pregap_lba_len = (toc->track[track - 1].audio ? 0 : (toc->track[track - 1].lba - toc->track[track - 1].lba_start));

   if (!track_size || pregap_lba_len > track_size
         || track_size - pregap_lba_len > UINT32_MAX / 2352)
      return 1;
   toc->track[track - 1].track_bytes = (track_size - pregap_lba_len) * 2352;
   toc->track[track - 1].mode = buf[6] & 0xF;

#ifdef CDROM_DEBUG
   printf("[CDROM] Track %d Info: ", track);
   printf("Copy: %d ", (buf[5] & 0x10) > 0);
   printf("Data Mode: %d ", toc->track[track - 1].mode);
   printf("LBA Start: %d (%d) ", lba, toc->track[track - 1].lba);
   printf("Track Size: %d\n", track_size);
   fflush(stdout);
#endif

   return 0;
}

int cdrom_set_read_speed(libretro_vfs_implementation_file *stream, unsigned speed)
{
   /* MMC Command: SET CD SPEED */
   unsigned char cmd[] = {0xBB, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

   cmd[2] = (speed >> 24) & 0xFF;
   cmd[3] = (speed >> 16) & 0xFF;
   cmd[4] = (speed >> 8) & 0xFF;
   cmd[5] = speed & 0xFF;

   return cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cmd, sizeof(cmd), 0);
}

int cdrom_write_cue(libretro_vfs_implementation_file *stream, char **out_buf, size_t *out_len, char cdrom_drive, unsigned char *num_tracks, cdrom_toc_t *toc)
{
   int i;
   unsigned char *buf = NULL;
   cdrom_toc_t *built = NULL;
   unsigned char tracks = 0;
   unsigned short data_len = 0;
   size_t _len = 0, pos = 0;
   int rv = 0;

   if (!out_buf || !out_len || !num_tracks || !toc)
   {
#ifdef CDROM_DEBUG
      printf("[CDROM] Invalid buffer/length pointer for CDROM cue sheet\n");
      fflush(stdout);
#endif
      return 1;
   }

   *out_buf = NULL;
   *out_len = 0;
   *num_tracks = 0;
   buf = (unsigned char*)calloc(1, 2352);
   built = (cdrom_toc_t*)calloc(1, sizeof(*built));
   if (!buf || !built)
      goto error;
   built->drive = cdrom_drive;
   cdrom_set_read_speed(stream, 0xFFFFFFFF);

   rv = cdrom_read_subq(stream, buf, 2352);

   if (rv)
      goto error;

   data_len = buf[0] << 8 | buf[1];
   if (data_len < 2 || data_len > 2350 || (data_len - 2) % 11)
      goto error;

   for (i = 0; i < (data_len - 2) / 11; i++)
   {
      unsigned char adr = (buf[4 + (i * 11) + 1] >> 4) & 0xF;
      unsigned char tno = buf[4 + (i * 11) + 2];
      unsigned char point = buf[4 + (i * 11) + 3];
      unsigned char pmin = buf[4 + (i * 11) + 8];

      if (/*(control == 4 || control == 6) && */adr == 1 && tno == 0 && point == 0xA1)
      {
         if (!pmin || pmin > 99)
            goto error;
         if (pmin > tracks)
            tracks = pmin;
#ifdef CDROM_DEBUG
         printf("[CDROM] Number of CDROM tracks: %d\n", tracks);
         fflush(stdout);
#endif
      }
   }

   if (!tracks || tracks > 99)
   {
#ifdef CDROM_DEBUG
      printf("[CDROM] Invalid number of CDROM tracks: %d\n", *num_tracks);
      fflush(stdout);
#endif
      goto error;
   }

   _len            = CDROM_CUE_TRACK_BYTES * tracks;
   built->num_tracks = tracks;
   *out_buf        = (char*)calloc(1, _len);
   if (!*out_buf)
      goto error;

   for (i = 0; i < (data_len - 2) / 11; i++)
   {
      /*unsigned char session_num = buf[4 + (i * 11) + 0];*/
      unsigned char adr = (buf[4 + (i * 11) + 1] >> 4) & 0xF;
      unsigned char control = buf[4 + (i * 11) + 1] & 0xF;
      unsigned char tno = buf[4 + (i * 11) + 2];
      unsigned char point = buf[4 + (i * 11) + 3];
      /*unsigned char amin = buf[4 + (i * 11) + 4];
      unsigned char asec = buf[4 + (i * 11) + 5];
      unsigned char aframe = buf[4 + (i * 11) + 6];*/
      unsigned char pmin = buf[4 + (i * 11) + 8];
      unsigned char psec = buf[4 + (i * 11) + 9];
      unsigned char pframe = buf[4 + (i * 11) + 10];
      unsigned lba = cdrom_msf_to_lba(pmin, psec, pframe);

      /*printf("i %d control %d adr %d tno %d point %d: amin %d asec %d aframe %d pmin %d psec %d pframe %d\n", i, control, adr, tno, point, amin, asec, aframe, pmin, psec, pframe);*/
      /* why is control always 0? */

      if (/*(control == 4 || control == 6) && */adr == 1 && tno == 0 && point >= 1 && point <= 99)
      {
         bool audio = false;
         const char *track_type = "MODE1/2352";
         if (point > tracks || built->track[point - 1].track_num
               || psec >= 60 || pframe >= 75)
            goto error;

         audio = (!(control & 0x4) && !(control & 0x5));

#ifdef CDROM_DEBUG
         printf("[CDROM] Track %02d CONTROL %01X ADR %01X AUDIO? %d\n", point, control, adr, audio);
         fflush(stdout);
#endif

         built->track[point - 1].track_num = point;
         built->track[point - 1].min = pmin;
         built->track[point - 1].sec = psec;
         built->track[point - 1].frame = pframe;
         built->track[point - 1].lba = lba;
         built->track[point - 1].audio = audio;

         if (cdrom_read_track_info(stream, point, built))
            goto error;

         if (audio)
            track_type = "AUDIO";
         else if (built->track[point - 1].mode == 1)
            track_type = "MODE1/2352";
         else if (built->track[point - 1].mode == 2)
            track_type = "MODE2/2352";

#if defined(_WIN32) && !defined(_XBOX)
         pos += snprintf(*out_buf + pos, _len - pos, "FILE \"cdrom://%c:/drive-track%02d.bin\" BINARY\n", cdrom_drive, point);
#else
         pos += snprintf(*out_buf + pos, _len - pos, "FILE \"cdrom://drive%c-track%02d.bin\" BINARY\n", cdrom_drive, point);
#endif
         pos += snprintf(*out_buf + pos, _len - pos, "  TRACK %02d %s\n", point, track_type);

         {
            unsigned pregap_lba_len = built->track[point - 1].lba - built->track[point - 1].lba_start;

            if (built->track[point - 1].audio && pregap_lba_len > 0)
            {
               unsigned char min = 0;
               unsigned char sec = 0;
               unsigned char frame = 0;

               cdrom_lba_to_msf(pregap_lba_len, &min, &sec, &frame);

               pos += snprintf(*out_buf + pos, _len - pos, "    INDEX 00 00:00:00\n");
               pos += snprintf(*out_buf + pos, _len - pos, "    INDEX 01 %02u:%02u:%02u\n", (unsigned)min, (unsigned)sec, (unsigned)frame);
            }
            else
               pos += snprintf(*out_buf + pos, _len - pos, "    INDEX 01 00:00:00\n");
         }
      }
   }

   for (i = 0; i < tracks; i++)
      if (!built->track[i].track_num)
         goto error;
   memcpy(toc, built, sizeof(*toc));
   *num_tracks = tracks;
   *out_len = pos + 1;
   free(built);
   free(buf);
   return 0;

error:
   free(built);
   free(buf);
   free(*out_buf);
   *out_buf = NULL;
   *out_len = 0;
   return 1;
}

/* needs 32 bytes for full vendor, product and version */
static void cdrom_inquiry_model(const unsigned char *buf, char *s, size_t len)
{
   if (s && len >= 32)
   {
      memset(s, 0, len);
      /* vendor */
      memcpy(s, buf + 8, 8);
      s[8] = ' ';
      /* product */
      memcpy(s + 9, buf + 16, 16);
      s[25] = ' ';
      /* version */
      memcpy(s + 26, buf + 32, 4);
   }
}

int cdrom_get_inquiry(libretro_vfs_implementation_file *stream, char *s, size_t len, bool *is_cdrom)
{
   /* MMC Command: INQUIRY */
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x12, 0, 0, 0, 0xff, 0};
   unsigned char buf[256] = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);
   bool cdrom = false;

   if (rv)
      return 1;

   cdrom_inquiry_model(buf, s, len);
   cdrom = (buf[0] == 5);

   if (is_cdrom && cdrom)
      *is_cdrom = true;

#ifdef CDROM_DEBUG
   printf("[CDROM] Device Model: %s (is CD-ROM? %s)\n", s, (cdrom ? "yes" : "no"));
#endif
   return 0;
}

/* Unlike READ CD, cooked DVD reads carry a logical block address and
 * never use CD MSF, pregaps, or the 2352-byte raw-sector cache. */
static int cdrom_transfer_blocks(libretro_vfs_implementation_file *stream,
      void *s, size_t len, unsigned char *cdb, size_t cdb_len)
{
   unsigned char sense[CDROM_MAX_SENSE_BYTES] = {0};
   int rv;
   if (!stream || !s)
      return 1;
   if (stream->cdrom && stream->cdrom->media_changed
         && (cdb[0] == 0x28 || cdb[0] == 0xB9))
      return 1;
#if defined(__linux__) && !defined(ANDROID)
   if (!stream->fp)
      return 1;
   rv = cdrom_send_command_linux(fileno(stream->fp), DIRECTION_IN,
         s, len, cdb, cdb_len, sense, sizeof(sense));
#elif defined(_WIN32) && !defined(_XBOX)
   if (!stream->fh || stream->fh == INVALID_HANDLE_VALUE)
      return 1;
   rv = cdrom_send_command_win32(stream, DIRECTION_IN,
         s, len, cdb, cdb_len, sense, sizeof(sense));
#else
   (void)len;
   (void)cdb;
   (void)cdb_len;
   (void)sense;
   return 1;
#endif
   if (rv)
      cdrom_observe_media_change(stream, sense);
   return rv;
}

#if defined(_WIN32) && !defined(_XBOX)
/* Windows' optical class driver tracks DVD sessions separately from SPTI.
 * Use its documented key IOCTLs for configured RPC-II drives. READ_KEY may
 * initialize a factory-unset region, so a raw, read-only REPORT_RPC guard
 * is mandatory before START_SESSION. Never use GET_REGION or SET_RPC. */
static int cdrom_dvd_command_native_win32(
      libretro_vfs_implementation_file *stream, const uint8_t cdb[12],
      void *data, size_t bytes)
{
   unsigned format = cdb[10] & 63, agid = cdb[10] >> 6;
   DWORD actual = 0, ioctl_code = CDROM_IOCTL_DVD_READ_KEY;
   ULONG session;
   cdrom_dvd_key_t *key;
   union
   {
      cdrom_dvd_key_t alignment;
      uint8_t bytes[64];
   } small_key;
   uint8_t *storage = small_key.bytes;
   uint8_t *wire = (uint8_t *)data;
   size_t length = 0, payload = 0;
   bool success;
   if (cdb[0] == 0xa4 && format == 0)
   {
      uint8_t rpc_cdb[12] = {0xa4, 0, 0, 0, 0, 0, 0, 0, 0, 8, 8, 0};
      uint8_t sense[CDROM_MAX_SENSE_BYTES] = {0};
      uint8_t *rpc;
      int rv;
      if (bytes != 8)
         return 1;
      rpc = (uint8_t *)memalign_alloc(4096, 8);
      if (!rpc)
         return 1;
      memset(rpc, 0, 8);
      rv = cdrom_send_command_win32(stream, DIRECTION_IN, rpc, 8,
            rpc_cdb, sizeof(rpc_cdb), sense, sizeof(sense));
      /* Unknown, RPC-I and factory-unset drives retain the raw path.
       * This also prevents Windows' implicit first-region initialization. */
      success = !rv && !rpc[0] && rpc[1] == 6
            && (rpc[4] >> 6) != 0 && rpc[6] == 1;
#ifdef RDVD_CSS_DISC_TEST_TRACE
      fprintf(stderr, "Native DVD RPC guard result %d length %u type %u scheme %u\n",
            rv, rpc[1], rpc[4] >> 6, rpc[6]);
#endif
      memalign_free(rpc);
      if (!success)
         return -1;
      session = 0;
      if (!DeviceIoControl(stream->fh, CDROM_IOCTL_DVD_START_SESSION, NULL, 0,
               &session, sizeof(session), &actual, NULL))
      {
#ifdef RDVD_CSS_DISC_TEST_TRACE
         fprintf(stderr, "Native DVD START failed %lu\n", (unsigned long)GetLastError());
#endif
         return -1;
      }
#ifdef RDVD_CSS_DISC_TEST_TRACE
      fprintf(stderr, "Native DVD START session %lu bytes %lu\n",
            (unsigned long)session, (unsigned long)actual);
#endif
      if (actual != sizeof(session) || session > 3)
         return 1;
      if (stream->dvd_native_agids & (1U << session))
         return 1;
      stream->dvd_native_agids |= (uint8_t)(1U << session);
      memset(data, 0, bytes);
      wire[1] = 6;
      wire[7] = (uint8_t)(session << 6);
      return 0;
   }
   if (!(stream->dvd_native_agids & (1U << agid))
         || (cdb[0] == 0xa4 && format == 8)
         || (cdb[0] == 0xad && cdb[7] != 2))
      return -1;
   if (cdb[0] == 0xa4 && format == 63)
   {
      session = agid;
      if (!DeviceIoControl(stream->fh, CDROM_IOCTL_DVD_END_SESSION, &session,
               sizeof(session), NULL, 0, &actual, NULL))
         return 1;
      stream->dvd_native_agids &= (uint8_t)~(1U << agid);
      return 0;
   }
   if (cdb[0] == 0xad && cdb[7] == 2 && bytes == 2052)
   {
      payload = 2048;
      length = CDROM_DVD_KEY_HEAD + 2048;
   }
   else if (format == 1 && bytes == 16)
   {
      payload = 10;
      length = CDROM_DVD_KEY_HEAD + 12;
   }
   else if ((format == 2 || format == 3 || format == 4) && bytes == 12)
   {
      payload = 5;
      length = CDROM_DVD_KEY_HEAD + 8;
   }
   else if (format == 5 && bytes == 8 && cdb[0] == 0xa4)
   {
      payload = 4;   /* DVD_ASF */
      length = CDROM_DVD_KEY_HEAD + 4;
   }
   else
      return 1;
   if (length > sizeof(small_key.bytes))
   {
      storage = (uint8_t *)malloc(length);
      if (!storage)
         return 1;
   }
   memset(storage, 0, length);
   key = (cdrom_dvd_key_t *)storage;
   key->KeyLength = (ULONG)length;
   key->SessionId = agid;
   key->KeyType = cdb[0] == 0xad ? CDROM_DVD_DISK_KEY : (ULONG)format;
   if (cdb[0] == 0xa3)
   {
      ioctl_code = CDROM_IOCTL_DVD_SEND_KEY;
      memcpy(key->KeyData, wire + 4, payload);
   }
   else if (format == 4 && cdb[0] == 0xa4)
   {
      uint32_t lba = ((uint32_t)cdb[2] << 24) | ((uint32_t)cdb[3] << 16)
            | ((uint32_t)cdb[4] << 8) | cdb[5];
      /* The class driver accepts a byte offset and converts to DVD LBA. */
      key->Parameters.TitleOffset.QuadPart = (LONGLONG)lba * 2048;
   }
   success = DeviceIoControl(stream->fh, ioctl_code, key, (DWORD)length,
         key, (DWORD)length, &actual, NULL) != 0;
#ifdef RDVD_CSS_DISC_TEST_TRACE
   fprintf(stderr, "Native DVD KEY ioctl %lx type %u success %u error %lu bytes %lu\n",
         (unsigned long)ioctl_code, (unsigned)key->KeyType, success ? 1U : 0U,
         success ? 0UL : (unsigned long)GetLastError(), (unsigned long)actual);
#endif
   if (success && cdb[0] != 0xa3)
   {
      success = actual >= CDROM_DVD_KEY_HEAD + payload;
      if (success)
      {
         memset(wire, 0, bytes);
         wire[0] = (uint8_t)((bytes - 2) >> 8);
         wire[1] = (uint8_t)(bytes - 2);
         if (cdb[0] == 0xa4 && format == 4)
         {
            /* Windows' copyright/sector/CGMS flags occupy bits 6..3;
             * MMC reports the same fields in bits 7..4. */
            wire[4] = (uint8_t)((key->KeyFlags & 0x78) << 1);
            memcpy(wire + 5, key->KeyData, payload);
         }
         else if (cdb[0] == 0xa4 && format == 5)
            wire[7] = key->KeyData[3] & 1;   /* DVD_ASF's SuccessFlag */
         else
            memcpy(wire + 4, key->KeyData, payload);
      }
   }
   memset(storage, 0, length);
   if (storage != small_key.bytes)
      free(storage);
   return success ? 0 : 1;
}
#endif

int cdrom_dvd_command(libretro_vfs_implementation_file *stream,
      const uint8_t command[12], enum cdrom_dvd_direction direction,
      void *data, size_t bytes, size_t *transferred)
{
   unsigned char cdb[12], sense[CDROM_MAX_SENSE_BYTES] = {0};
   void *aligned = data;
   CDROM_CMD_Direction dir;
   unsigned format;
   int rv = 1;
   if (!transferred) return 1;
   *transferred = 0;
   if (!stream || !command || (bytes && !data) || bytes > 2052
         || bytes != (((size_t)command[8] << 8) | command[9])) return 1;
   if (stream->cdrom && stream->cdrom->media_changed) return 1;
   format = command[10] & 0x3f;
   if (command[0] == 0xa3)
   {
      if (direction != CDROM_DVD_WRITE || (format != 1 && format != 3)) return 1;
   }
   else if (command[0] == 0xa4)
   {
      if (format == 0x3f)
      {
         if (bytes || direction != CDROM_DVD_NONE) return 1;
      }
      else if (direction != CDROM_DVD_READ || (format != 0 && format != 1
               && format != 2 && format != 4 && format != 5 && format != 8)) return 1;
   }
   else if (command[0] == 0xad)
   {
      if (direction != CDROM_DVD_READ || (command[7] != 1 && command[7] != 2)) return 1;
   }
   else return 1;
#if defined(_WIN32) && !defined(_XBOX)
   if (stream->fh && stream->fh != INVALID_HANDLE_VALUE)
   {
      rv = cdrom_dvd_command_native_win32(stream, command, data, bytes);
      if (rv >= 0)
      {
         if (!rv)
            *transferred = bytes;
         return rv;
      }
   }
#endif
   dir = direction == CDROM_DVD_READ ? DIRECTION_IN
      : direction == CDROM_DVD_WRITE ? DIRECTION_OUT : DIRECTION_NONE;
   if (bytes && ((uintptr_t)data & 4095))
   {
      /* SCSI pass-through can require adapter alignment. Only this bounded
       * unaligned fallback copies; aligned caller buffers transfer directly. */
      aligned = memalign_alloc(4096, bytes);
      if (!aligned) return 1;
      if (direction == CDROM_DVD_WRITE) memcpy(aligned, data, bytes);
   }
   memcpy(cdb, command, sizeof(cdb));
#if defined(__linux__) && !defined(ANDROID)
   if (stream->fp)
      rv = cdrom_send_command_linux(fileno(stream->fp), dir, aligned, bytes, cdb, sizeof(cdb), sense, sizeof(sense));
#elif defined(_WIN32) && !defined(_XBOX)
   if (stream->fh && stream->fh != INVALID_HANDLE_VALUE)
      rv = cdrom_send_command_win32(stream, dir, aligned, bytes, cdb, sizeof(cdb), sense, sizeof(sense));
#else
   (void)dir;
#endif
   if (rv) cdrom_observe_media_change(stream, sense);
   else
   {
      if (aligned != data && direction == CDROM_DVD_READ) memcpy(data, aligned, bytes);
      *transferred = bytes;
   }
   if (aligned != data) memalign_free(aligned);
   return rv;
}

int cdrom_get_media_profile(libretro_vfs_implementation_file *stream,
      uint16_t *profile)
{
   unsigned char cdb[10] = {0x46, 0, 0, 0, 0, 0, 0, 0, 8, 0};
   unsigned char *buf;
   uint32_t size;
   int rv;
   if (!profile)
      return 1;
   *profile = 0;
   buf = (unsigned char*)memalign_alloc(4096, 8);
   if (!buf)
      return 1;
   memset(buf, 0, 8);
   rv = cdrom_transfer_blocks(stream, buf, 8, cdb, sizeof(cdb));
   size = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16)
        | ((uint32_t)buf[2] << 8) | buf[3];
   if (!rv && size >= 4)
      *profile = (uint16_t)(((unsigned)buf[6] << 8) | buf[7]);
   memalign_free(buf);
   return rv || size < 4 ? 1 : 0;
}

int cdrom_get_capacity(libretro_vfs_implementation_file *stream,
      uint64_t *blocks, uint32_t *block_size)
{
   unsigned char cdb[10] = {0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0};
   unsigned char *buf;
   uint32_t last, size;
   int rv;
   if (blocks)
      *blocks = 0;
   if (block_size)
      *block_size = 0;
   if (!stream || !blocks || !block_size)
      return 1;
   buf = (unsigned char*)memalign_alloc(4096, 8);
   if (!buf)
      return 1;
   memset(buf, 0, 8);
   rv = cdrom_transfer_blocks(stream, buf, 8, cdb, sizeof(cdb));
   last = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16)
        | ((uint32_t)buf[2] << 8) | buf[3];
   size = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16)
        | ((uint32_t)buf[6] << 8) | buf[7];
   memalign_free(buf);
   if (rv || last == UINT32_MAX || !size)
      return 1;
   *blocks     = (uint64_t)last + 1;
   *block_size = size;
   return 0;
}

int cdrom_read_blocks(libretro_vfs_implementation_file *stream,
      uint32_t lba, uint32_t count, void *s)
{
   unsigned char cdb[10] = {0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0};
   unsigned char *dst = (unsigned char*)s;
   unsigned char *bounce = NULL;
   int rv = 0;
   if (!stream || (!s && count)
         || (uint64_t)lba + count > (uint64_t)UINT32_MAX + 1
         || (uint64_t)count * 2048 > SIZE_MAX)
      return 1;
   if (!count)
      return 0;
   /* Bounded 64KiB commands suit older optical adapters as well as DVD.
    * A conservative page alignment avoids imposing device-specific
    * alignment requirements on VFS callers. */
   if ((uintptr_t)dst & 4095)
   {
      bounce = (unsigned char*)memalign_alloc(4096, (count > 32 ? 32 : count) * 2048);
      if (!bounce)
         return 1;
   }
   while (count)
   {
      uint32_t n = count > 32 ? 32 : count;
      size_t bytes = (size_t)n * 2048;
      cdb[2] = (unsigned char)(lba >> 24);
      cdb[3] = (unsigned char)(lba >> 16);
      cdb[4] = (unsigned char)(lba >> 8);
      cdb[5] = (unsigned char)lba;
      cdb[7] = (unsigned char)(n >> 8);
      cdb[8] = (unsigned char)n;
      rv = cdrom_transfer_blocks(stream, bounce ? bounce : dst,
            bytes, cdb, sizeof(cdb));
      if (rv)
         break;
      if (bounce)
         memcpy(dst, bounce, bytes);
      dst   += bytes;
      lba   += n;
      count -= n;
   }
   if (bounce)
      memalign_free(bounce);
   return rv;
}

int cdrom_read_frames(libretro_vfs_implementation_file *stream,
      unsigned lba, unsigned count, void *s)
{
   /* MMC Command: READ CD MSF */
   unsigned char cdb[] = {0xB9, 0, 0, 0, 0, 0, 0, 0, 0, 0xF8, 0, 0};
   if (!stream || !s || !count || count > CDROM_FRAMES_MAX
         || lba >= 256 * 60 * 75 - count)
      return 1;
   cdrom_lba_to_msf(lba, &cdb[3], &cdb[4], &cdb[5]);
#ifdef __APPLE__
   return cdrom_read(stream, NULL, cdb[3], cdb[4], cdb[5], s,
         (size_t)count * 2352, 0);
#else
   cdrom_lba_to_msf(lba + count, &cdb[6], &cdb[7], &cdb[8]);
   return cdrom_transfer_blocks(stream, s, (size_t)count * 2352,
         cdb, sizeof(cdb));
#endif
}

int cdrom_read(libretro_vfs_implementation_file *stream,
      cdrom_group_timeouts_t *timeouts, unsigned char min,
      unsigned char sec, unsigned char frame, void *s,
      size_t len, size_t skip)
{
   /* MMC Command: READ CD MSF */
   unsigned char cdb[] = {0xB9, 0, 0, 0, 0, 0, 0, 0, 0, 0xF8, 0, 0};
   int rv;
   size_t frames;
   unsigned frame_end;
   unsigned start = cdrom_msf_to_lba(min, sec, frame);
   if (!stream || (!s && len) || sec >= 60 || frame >= 75
         || skip >= 2352 || len > SIZE_MAX - skip)
      return 1;
   frames = (len + skip) / 2352 + ((len + skip) % 2352 != 0);
   if (frames > 256 * 60 * 75 - 1 - start)
      return 1;
   frame_end = start + (unsigned)frames;

   cdb[3] = min;
   cdb[4] = sec;
   cdb[5] = frame;

   if (frames <= 1)
   {
      cdrom_lba_to_msf(frame_end, &cdb[6], &cdb[7], &cdb[8]);
#ifdef CDROM_DEBUG
      printf("[CDROM] single-frame read: %d %d %d skip %" PRId64 "\n", cdb[3], cdb[4], cdb[5], skip);
      fflush(stdout);
#endif
   }
   else
   {
      cdrom_lba_to_msf(frame_end, &cdb[6], &cdb[7], &cdb[8]);

#ifdef CDROM_DEBUG
      printf("[CDROM] multi-frame read: %d sectors starting from %02d:%02d:%02d skip %" PRId64 "\n", (int)frames, cdb[3], cdb[4], cdb[5], skip);
      fflush(stdout);
#endif
   }

   /* The dispatcher stages partial/unaligned or multi-sector reads; a
    * complete page-aligned single sector can use the caller's buffer. */
   rv = cdrom_send_command(stream, DIRECTION_IN, s, len, cdb, sizeof(cdb), skip);

#ifdef CDROM_DEBUG
   printf("[CDROM] read msf status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
   {
      if (stream->cdrom)
         stream->cdrom->last_frame_valid = false;
      return 1;
   }

   return 0;
}

int cdrom_stop(libretro_vfs_implementation_file *stream)
{
   /* MMC Command: START STOP UNIT */
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x1B, 0, 0, 0, 0x0, 0};
   int rv = cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] stop status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return 1;

   return 0;
}

int cdrom_unlock(libretro_vfs_implementation_file *stream)
{
   /* MMC Command: PREVENT ALLOW MEDIUM REMOVAL */
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x1E, 0, 0, 0, 0x2, 0};
   int rv = cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] persistent prevent clear status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return 1;

   cdb[4] = 0x0;

   rv = cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] prevent clear status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return 1;

   return 0;
}

int cdrom_open_tray(libretro_vfs_implementation_file *stream)
{
   /* MMC Command: START STOP UNIT */
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x1B, 0, 0, 0, 0x2, 0};
   int rv;

   cdrom_unlock(stream);
   cdrom_stop(stream);

   rv = cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] open tray status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return 1;

   return 0;
}

int cdrom_close_tray(libretro_vfs_implementation_file *stream)
{
   /* MMC Command: START STOP UNIT */
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x1B, 0, 0, 0, 0x3, 0};
   int rv = cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] close tray status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return 1;

   return 0;
}

#if (defined(__linux__) && !defined(ANDROID)) || (defined(_WIN32) && !defined(_XBOX))
static bool cdrom_drive_model(const char *path, char *model, size_t size)
{
   bool is_cdrom = false;
   RFILE *file;
#if defined(__linux__) && !defined(ANDROID) && !defined(CDROM_DEBUG)
   /* A raw probe has no sector cache or retries. Buffered SG_IO
    * accepts the response directly without a page-aligned bounce. */
   if (filestream_uses_builtin_open())
   {
      unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x12, 0, 0, 0, 0xff, 0};
      unsigned char sense[CDROM_MAX_SENSE_BYTES] = {0};
      unsigned char buf[256] = {0};
      int fd = open(path, O_RDONLY);
      int rv;
      if (fd < 0)
         return false;
      rv = cdrom_send_command_linux(fd, DIRECTION_IN, buf, sizeof(buf),
            cdb, sizeof(cdb), sense, sizeof(sense));
      close(fd);
      if (rv || buf[0] != 5)
         return false;
      cdrom_inquiry_model(buf, model, size);
      return true;
   }
#endif
   file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   if (!file)
   {
#ifdef CDROM_DEBUG
      printf("[CDROM] Could not open %s, please check permissions.\n", path);
      fflush(stdout);
#endif
      return false;
   }
   cdrom_get_inquiry(filestream_get_vfs_handle(file), model, size, &is_cdrom);
   filestream_close(file);
   return is_cdrom;
}
#endif

bool cdrom_visit_available_drives(cdrom_drive_visit_t visit, void *ctx)
{
   bool found = false;
#if defined(__linux__) && !defined(ANDROID)
   struct RDIR *dir = retro_opendir_include_hidden("/dev", false);
   char path[sizeof("/dev/") + NAME_MAX] = "/dev/";
   char model[32];
#ifdef CDROM_DEBUG
   bool saw_sg = false;
#endif
   if (!dir)
      return false;
   if (retro_dirent_error(dir))
   {
      retro_closedir(dir);
      return false;
   }
   while (retro_readdir(dir))
   {
      const char *name = retro_dirent_get_name(dir);
      if (!name || !string_starts_with_size(name, "sg", STRLEN_CONST("sg"))
            || retro_dirent_is_dir(dir, NULL))
         continue;
      if (strlcpy(path + STRLEN_CONST("/dev/"), name, sizeof(path) - STRLEN_CONST("/dev/"))
            >= sizeof(path) - STRLEN_CONST("/dev/"))
         continue;
#ifdef CDROM_DEBUG
      saw_sg = true;
#endif
      if (!cdrom_drive_model(path, model, sizeof(model)))
         continue;
      found = true;
      if (!visit)
         break;
      visit(ctx, '0' + (int)strtol(name + 2, NULL, 10), *model ? model : "Unknown Drive");
   }
   retro_closedir(dir);
#ifdef CDROM_DEBUG
   if (!saw_sg)
   {
      char *modules = NULL;
      int64_t len = 0;
      if (filestream_read_file("/proc/modules", (void**)&modules, &len))
      {
         printf("[CDROM] No sg devices found and sg kernel module is %sloaded.\n",
               compat_strcasestr(modules, "sg ") ? "" : "not ");
         free(modules);
      }
      else
         printf("[CDROM] No sg devices found, could not check if sg kernel module is loaded.\n");
      fflush(stdout);
   }
#endif
#endif
#if defined(_WIN32) && !defined(_XBOX)
   DWORD drive_mask = GetLogicalDrives();
   int i;
   char model[32];

   for (i = 0; i < (int)(sizeof(DWORD) * 8); i++)
   {
      char path[]       = {"a:\\"};
      char cdrom_path[32];

      path[0]          += i;

      /* this drive letter doesn't exist */
      if (!(drive_mask & ((DWORD)1 << i)))
         continue;

      if (GetDriveTypeA(path) != DRIVE_CDROM)
         continue;

      /* INQUIRY needs only the device handle; a track or cue path
       * would read the TOC and spin up the drive. */
      if (!cdrom_device_filldevicepath(cdrom_path, sizeof(cdrom_path),
               (char)('A' + i)))
         continue;

      if (cdrom_drive_model(cdrom_path, model, sizeof(model)))
      {
         found = true;
         if (!visit)
            break;
         visit(ctx, path[0], *model ? model : "Unknown Drive");
      }
   }
#endif
#if defined(__APPLE__)
   {
      int idx;

      for (idx = 0; idx < 10; idx++)
      {
         libretro_vfs_implementation_file tmp;
         void                            *plugin     = NULL;
         void                            *mmc        = NULL;
         bool                             is_cdrom   = false;
         char                             drive_model[32] = {0};

         /* MMC only (no /dev/rdiskN): INQUIRY works without media and
          * without the raw device, so enumeration never needs the fd. */
         if (cdrom_macos_open(idx, &plugin, &mmc, NULL) != 0)
            break;

         memset(&tmp, 0, sizeof(tmp));
         tmp.iokit_plugin = plugin;
         tmp.iokit_mmc    = mmc;
         tmp.fd           = -1;

         cdrom_get_inquiry(&tmp, drive_model, sizeof(drive_model), &is_cdrom);
         cdrom_macos_close(plugin, mmc, -1);

         if (!is_cdrom)
            continue;

         found = true;
         if (!visit)
            break;
         visit(ctx, '0' + idx, *drive_model ? drive_model : "Unknown Drive");
      }
   }
#endif
   return found;
}

bool cdrom_is_media_inserted(libretro_vfs_implementation_file *stream)
{
   /* MMC Command: TEST UNIT READY */
   unsigned char cdb[CDROM_MIN_BUFSIZE] = {0x00, 0, 0, 0, 0, 0};
   int rv = cdrom_send_command(stream, DIRECTION_NONE, NULL, 0, cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] media inserted status code %d\n", rv);
   fflush(stdout);
#endif

   /* Will also return false if the drive is simply not ready yet (tray open, disc spinning back up after tray closed etc).
    * Command will not block or wait for media to become ready. */
   if (rv)
      return false;

   return true;
}

bool cdrom_drive_has_media(const char drive)
{
   RFILE *file;
   char cdrom_path_bin[256] = {0};

   cdrom_device_filldevicepath(cdrom_path_bin, sizeof(cdrom_path_bin), drive);

   file = filestream_open(cdrom_path_bin, RETRO_VFS_FILE_ACCESS_READ, 0);

   if (file)
   {
      libretro_vfs_implementation_file *stream = filestream_get_vfs_handle(file);
      bool has_media = cdrom_is_media_inserted(stream);

      filestream_close(file);

      return has_media;
   }

   return false;
}

bool cdrom_set_read_cache(libretro_vfs_implementation_file *stream, bool enabled)
{
   int i;
   /* MMC Command: MODE SENSE (10) and MODE SELECT (10) */
   unsigned char cdb_sense_changeable[] = {0x5A, 0, 0x48, 0, 0, 0, 0, 0, 0x14, 0};
   unsigned char cdb_sense[]            = {0x5A, 0, 0x8, 0, 0, 0, 0, 0, 0x14, 0};
   unsigned char cdb_select[]           = {0x55, 0x10, 0, 0, 0, 0, 0, 0, 0x14, 0};
   unsigned char buf[20]                = {0};
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf),
         cdb_sense_changeable, sizeof(cdb_sense_changeable), 0);

#ifdef CDROM_DEBUG
   printf("[CDROM] mode sense changeable status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return false;

   if (!(buf[10] & 0x1))
   {
      /* RCD (read cache disable) bit is not changeable */
#ifdef CDROM_DEBUG
      printf("[CDROM] RCD (read cache disable) bit is not changeable.\n");
      fflush(stdout);
#endif
      return false;
   }

   memset(buf, 0, sizeof(buf));

   rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb_sense, sizeof(cdb_sense), 0);

#ifdef CDROM_DEBUG
   printf("mode sense status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return false;

#ifdef CDROM_DEBUG
   printf("Mode sense data for caching mode page: ");

   for (i = 0; i < (int)sizeof(buf); i++)
      printf("%02X ", buf[i]);

   printf("\n");
   fflush(stdout);
#endif

   /* "When transferred during execution of the MODE SELECT (10) command, Mode Data Length is reserved." */
   for (i = 0; i < 8; i++)
      buf[i] = 0;

   if (enabled)
      buf[10] &= ~1;
   else
      buf[10] |=  1;

   rv = cdrom_send_command(stream, DIRECTION_OUT, buf, sizeof(buf), cdb_select, sizeof(cdb_select), 0);

#ifdef CDROM_DEBUG
   printf("mode select status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return false;

   return true;
}

bool cdrom_get_timeouts(libretro_vfs_implementation_file *stream, cdrom_group_timeouts_t *timeouts)
{
   /* MMC Command: MODE SENSE (10) */
   int rv;
   unsigned char cdb[]   = {0x5A, 0, 0x1D, 0, 0, 0, 0, 0, 0x14, 0};
   unsigned char buf[20] = {0};
   unsigned short g1     = 0;
   unsigned short g2     = 0;
   unsigned short g3     = 0;

   if (!timeouts)
      return false;

   rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);

#ifdef CDROM_DEBUG
   printf("get timeouts status code %d\n", rv);
   fflush(stdout);
#endif

   if (rv)
      return false;

   g1 = buf[14] << 8 | buf[15];
   g2 = buf[16] << 8 | buf[17];
   g3 = buf[18] << 8 | buf[19];

#ifdef CDROM_DEBUG
   {
      int i;

      printf("Mode sense data for timeout groups: ");

      for (i = 0; i < (int)sizeof(buf); i++)
         printf("%02X ", buf[i]);

      printf("\n");

      printf("Group 1 Timeout: %d\n", g1);
      printf("Group 2 Timeout: %d\n", g2);
      printf("Group 3 Timeout: %d\n", g3);

      fflush(stdout);
   }
#endif

   timeouts->g1_timeout = g1;
   timeouts->g2_timeout = g2;
   timeouts->g3_timeout = g3;

   return true;
}

bool cdrom_has_atip(libretro_vfs_implementation_file *stream)
{
   /* MMC Command: READ TOC/PMA/ATIP */
   unsigned char cdb[]     = {0x43, 0x2, 0x4, 0, 0, 0, 0, 0x9, 0x30, 0};
   unsigned char buf[32]   = {0};
   unsigned short atip_len = 0;
   int rv = cdrom_send_command(stream, DIRECTION_IN, buf, sizeof(buf), cdb, sizeof(cdb), 0);

   if (rv)
     return false;

   atip_len = buf[0] << 8 | buf[1];

#ifdef CDROM_DEBUG
   printf("ATIP Length %d, Disc Type %d, Disc Sub-Type %d\n",
         atip_len,
         (buf[6]  >> 6) & 0x1,
         ((buf[6] >> 5) & 0x1) << 2 | ((buf[6] >> 4) & 0x1) << 1 | ((buf[6] >> 3) & 0x1) << 0);
#endif

   if (atip_len < 5)
      return false;

   return true;
}

size_t cdrom_device_filldevicepath(char *s, size_t len, char drive)
{
   if (!s || !len)
      return 0;
   s[0] = '\0';
#if defined(_WIN32) && !defined(_XBOX)
   if ((drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z'))
      return snprintf(s, len, "cdrom://%c:/drive.device", drive);
#elif (defined(__linux__) && !defined(ANDROID)) || defined(__APPLE__)
   if (drive >= '0' && drive <= '9')
      return snprintf(s, len, "cdrom://drive%c.device", drive);
#else
   (void)drive;
#endif
   return 0;
}

size_t cdrom_device_fillimagepath(char *s, size_t len, char drive)
{
   if (!s || !len)
      return 0;
   s[0] = '\0';
#if defined(_WIN32) && !defined(_XBOX)
   if ((drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z'))
      return snprintf(s, len, "cdrom://%c:/drive.iso", drive);
#elif defined(__linux__) && !defined(ANDROID)
   if (drive >= '0' && drive <= '9')
      return snprintf(s, len, "cdrom://drive%c.iso", drive);
#else
   (void)drive;
#endif
   return 0;
}

size_t cdrom_device_fillcontentpath(char *s, size_t len, char drive)
{
   char device[64];
   uint16_t profile = 0;
   libretro_vfs_implementation_file *stream;
   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!cdrom_device_filldevicepath(device, sizeof(device), drive))
      return 0;
   stream = retro_vfs_file_open_impl(device, RETRO_VFS_FILE_ACCESS_READ, 0);
   if (!stream)
      return 0;
   cdrom_get_media_profile(stream, &profile);
   retro_vfs_file_close_impl(stream);
   if ((profile >= 0x10 && profile <= 0x17)
         || profile == 0x1a || profile == 0x1b
         || profile == 0x2a || profile == 0x2b)
      return cdrom_device_fillimagepath(s, len, drive);
   return cdrom_device_fillpath(s, len, drive, 0, true);
}

size_t cdrom_device_fillpath(char *s, size_t len, char drive,
      unsigned char track, bool is_cue)
{
   int _len = -1;
   if (!s || !len)
      return 0;
   s[0] = '\0';
#if defined(_WIN32)
   if (is_cue)
      _len = snprintf(s, len, "cdrom://%c:/drive.cue", drive);
   else
      _len = snprintf(s, len, "cdrom://%c:/drive-track%02d.bin",
            drive, track);
#elif defined(__linux__) || defined(__APPLE__)
   if (is_cue)
      _len = snprintf(s, len, "cdrom://drive%c.cue", drive);
   else
      _len = snprintf(s, len, "cdrom://drive%c-track%02d.bin",
            drive, track);
#else
   (void)drive;
   (void)track;
   (void)is_cue;
#endif
   if (_len < 0)
   {
      s[0] = '\0';
      return 0;
   }
   return (size_t)_len;
}
