/* winraw joypad: parsing only the newest report leaves the same state
 * as parsing every report.
 *
 * Reports read in bulk are not parsed as they come. The newest of
 * each report ID is held per controller (winraw_joypad_take_hid()) and
 * parsed once the read is done (winraw_joypad_parse_held()). That is
 * only right if what it leaves - buttons, axes, hats - is what parsing
 * every report in turn would have left.
 *
 * The driver is included whole, with its Win32/HID calls routed to a
 * fake controller that splits its state across report IDs: buttons, X
 * and Y in one, Z and a hat in another, single axes in two more, and
 * two that carry nothing the driver reads. Two of that controller are
 * connected. Thousands of random bursts of reports - any IDs, any
 * values, several reports in one record, a report too big to hold,
 * more IDs in a burst than are held - go to one through the holding
 * path and to the other one report at a time, and after every burst
 * the two must read the same.
 *
 * Also checked: how many parses each took, that removing a
 * controller forgets what was held for it, and that the state the
 * driver lends the frontend in place of a copy is what its reads say. */
#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <setupapi.h>

/* ---- The fake controller -------------------------------------------- */
/* report: [id, b1, b2, b3, ...]
 *   id 1: b1 buttons 1..8 as bits, b2 X, b3 Y
 *   id 2: b1 Z, b2 hat (0..7, anything else centred)
 *   id 4: b1 Y
 *   id 5: b1 Z
 *   id 3, 6: nothing the driver reads */

static unsigned long parses;   /* one HidP_GetUsages per parsed report */

static UINT WINAPI fake_GetRawInputDeviceInfoA(HANDLE dev, UINT cmd,
      LPVOID data, PUINT size)
{
   switch (cmd)
   {
      case RIDI_DEVICEINFO:
      {
         RID_DEVICE_INFO *info = (RID_DEVICE_INFO*)data;
         info->dwType          = RIM_TYPEHID;
         info->hid.dwVendorId  = 0x054c;
         /* a product ID of its own each: the driver takes a second
          * device with the same IDs for the first one reconnecting */
         info->hid.dwProductId = (DWORD)(uintptr_t)dev;
         info->hid.usUsagePage = 0x01;
         info->hid.usUsage     = 0x05;
         return sizeof(*info);
      }
      case RIDI_DEVICENAME:
         *size = 0;
         return 0;
      case RIDI_PREPARSEDDATA:
         if (!data)
            *size = 16;
         else
            memset(data, 0x5a, 16);
         return 16;
   }
   return (UINT)-1;
}

static USHORT button_caps_count = 1;
static size_t zeroed_bytes;
static USHORT value_caps_count = 4;
static unsigned vendor_values;
static size_t value_bytes;
static unsigned wrong_pages;
static int fail_button_alloc;
static int fail_value_query;
static int split_slots;

static NTSTATUS NTAPI fake_HidP_GetCaps(PHIDP_PREPARSED_DATA pp,
      PHIDP_CAPS caps)
{
   (void)pp;
   memset(caps, 0, sizeof(*caps));
   caps->NumberInputButtonCaps = button_caps_count;
   caps->NumberInputValueCaps  = value_caps_count;
   return HIDP_STATUS_SUCCESS;
}

static NTSTATUS NTAPI fake_HidP_GetButtonCaps(HIDP_REPORT_TYPE type,
      PHIDP_BUTTON_CAPS caps, PUSHORT len, PHIDP_PREPARSED_DATA pp)
{
   (void)type; (void)pp;
   memset(caps, 0, *len * sizeof(*caps));
   caps->UsagePage      = 0x09;
   caps->IsRange        = TRUE;
   caps->Range.UsageMin = 1;
   caps->Range.UsageMax = 8;
   if (*len > 1)
   {
      unsigned i;
      for (i = 1; i < *len; i++)
      {
         caps[i].UsagePage      = 0x09;
         caps[i].NotRange.Usage = (USAGE)(8 + i);
      }
   }
   return HIDP_STATUS_SUCCESS;
}

static NTSTATUS NTAPI fake_HidP_GetValueCaps(HIDP_REPORT_TYPE type,
      PHIDP_VALUE_CAPS caps, PUSHORT len, PHIDP_PREPARSED_DATA pp)
{
   static const USAGE usages[] = { 0x30, 0x31, 0x32, 0x39, 0x33, 0x34, 0x35 };
   unsigned i;
   (void)type; (void)pp;
   if (fail_value_query)
      return HIDP_STATUS_INVALID_PREPARSED_DATA;
   memset(caps, 0, *len * sizeof(*caps));
   for (i = 0; i < *len && i < sizeof(usages) / sizeof(usages[0]); i++)
   {
      caps[i].UsagePage      = i < vendor_values ? 0xff00 : 0x01;
      if (vendor_values == 2 && usages[i] == 0x39)
         caps[i].UsagePage = 0xff01;
      caps[i].IsRange        = FALSE;
      caps[i].NotRange.Usage = usages[i];
      caps[i].BitSize        = 8;
      caps[i].LogicalMax     = (usages[i] == 0x39) ? 7 : 255;
      if (vendor_values == 2 && usages[i] == 0x32)
      {
         caps[i].LogicalMin = -128;
         caps[i].LogicalMax = 127;
      }
   }
   if (split_slots && *len >= 9)
   {
      caps[0].NotRange.Usage = 0x36;
      caps[6].NotRange.Usage = 0x37;
      caps[7] = caps[3];
      caps[8] = caps[0];
   }
   return HIDP_STATUS_SUCCESS;
}

static NTSTATUS NTAPI fake_HidP_GetUsages(HIDP_REPORT_TYPE type,
      USAGE page, USHORT link, PUSAGE list, PULONG len,
      PHIDP_PREPARSED_DATA pp, PCHAR report, ULONG report_len)
{
   const BYTE *r = (const BYTE*)report;
   ULONG n       = 0;
   unsigned i;
   (void)type; (void)link; (void)pp; (void)report_len;
   if (page != 0x09)
      wrong_pages++;
   parses++;
   if (r[0] != 1)
   {
      *len = 0;
      return HIDP_STATUS_INCOMPATIBLE_REPORT_ID;
   }
   for (i = 0; i < 8; i++)
      if (r[1] & (1 << i))
         list[n++] = (USAGE)(1 + i);
   *len = n;
   return HIDP_STATUS_SUCCESS;
}

static NTSTATUS NTAPI fake_HidP_GetUsageValue(HIDP_REPORT_TYPE type,
      USAGE page, USHORT link, USAGE usage, PULONG value,
      PHIDP_PREPARSED_DATA pp, PCHAR report, ULONG report_len)
{
   const BYTE *r = (const BYTE*)report;
   (void)type; (void)link; (void)pp; (void)report_len;
   if (page != ((vendor_values == 2 && usage == 0x39) ? 0xff01 : 0x01))
      wrong_pages++;
   switch (r[0])
   {
      case 1:
         if (usage == 0x30) { *value = r[2]; return HIDP_STATUS_SUCCESS; }
         if (usage == 0x31) { *value = r[3]; return HIDP_STATUS_SUCCESS; }
         break;
      case 2:
         if (usage == 0x32) { *value = r[1]; return HIDP_STATUS_SUCCESS; }
         if (usage == 0x39) { *value = r[2]; return HIDP_STATUS_SUCCESS; }
         break;
      case 4:
         if (usage == 0x31) { *value = r[1]; return HIDP_STATUS_SUCCESS; }
         break;
      case 5:
         if (usage == 0x32) { *value = r[1]; return HIDP_STATUS_SUCCESS; }
         break;
   }
   return HIDP_STATUS_INCOMPATIBLE_REPORT_ID;
}

#define GetRawInputDeviceInfoA fake_GetRawInputDeviceInfoA
#define HidP_GetCaps           fake_HidP_GetCaps
#define HidP_GetButtonCaps     fake_HidP_GetButtonCaps
#define HidP_GetValueCaps      fake_HidP_GetValueCaps
#define HidP_GetUsageValue     fake_HidP_GetUsageValue
#define HidP_GetUsages         fake_HidP_GetUsages

static unsigned report_copies;

static void *count_copy(void *dst, const void *src, size_t size)
{
   report_copies++;
   return memcpy(dst, src, size);
}

static void *large_caps;
static unsigned large_allocations;
static size_t trim_bytes;
static int fail_trim;
static unsigned button_trims;
static unsigned large_releases;

static void *count_trim(void *ptr, size_t bytes)
{
   if (bytes == 13 * sizeof(HIDP_VALUE_CAPS))
      button_trims++;
   trim_bytes = bytes;
   return fail_trim ? NULL : _expand(ptr, bytes);
}

static void count_free(void *ptr)
{
   if (ptr && ptr == large_caps)
   {
      large_releases++;
      large_caps = NULL;
   }
   free(ptr);
}

static void *count_malloc(size_t bytes)
{
   void *ptr;
   if (fail_button_alloc && bytes == 14 * sizeof(HIDP_BUTTON_CAPS))
      return NULL;
   ptr = malloc(bytes);
   if (ptr)
      memset(ptr, 0xa5, bytes);
   /* The fake preparsed data occupies 16 bytes. All other allocations
    * here are descriptor arrays or the final table of mapped values. */
   if (bytes >= 13 * sizeof(HIDP_VALUE_CAPS))
   {
      large_allocations++;
      large_caps = ptr;
   }
   else if (bytes != 16)
      value_bytes += bytes;
   return ptr;
}

static void *count_alloc(size_t count, size_t size)
{
   void *ptr = count_malloc(count * size);
   if (ptr)
   {
      zeroed_bytes += count * size;
      memset(ptr, 0, count * size);
   }
   return ptr;
}

#define malloc count_malloc
#define _expand count_trim
#define free count_free
#define calloc count_alloc
#define memcpy count_copy
#include "input/drivers_joypad/winraw_joypad.c"
#undef memcpy
#undef calloc
#undef malloc
#undef free
#undef _expand

/* the frontend's; the user's list is the settings', here none */
bool input_device_ignored(uint16_t vid, uint16_t pid)
{ return input_ignore_devices_check(NULL, vid, pid); }

/* ---- The frontend, as far as the driver links against it ------------ */

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
bool input_autoconfigure_connect(const char *name, const char *display_name,
      const char *phys, const char *driver, unsigned port,
      unsigned vid, unsigned pid)
{
   (void)name; (void)display_name; (void)phys; (void)driver;
   (void)port; (void)vid; (void)pid;
   return true;
}
bool input_autoconfigure_disconnect(unsigned port, const char *name)
{ (void)port; (void)name; return true; }
void winraw_queue_read(void) { }
void winraw_queue_claim_thread(bool claim) { (void)claim; }

/* ---- The test ------------------------------------------------------- */

#define HELD   ((HANDLE)(uintptr_t)0x1111)   /* goes through the holding path */
#define EVERY  ((HANDLE)(uintptr_t)0x2222)   /* every report parsed in turn */

static unsigned rng_state = 12345;
static unsigned rng(void)
{
   rng_state = rng_state * 1103515245u + 12345u;
   return (rng_state >> 16) & 0x7fff;
}

static int same_state(void)
{
   const winraw_joypad_joypad_data_t *a = &winraw_joypad_pads[0];
   const winraw_joypad_joypad_data_t *b = &winraw_joypad_pads[1];
   return !memcmp(&a->view, &b->view, sizeof(a->view));
}

int main(void)
{
   /* IDs a burst draws from: mostly the full-state report, as a real
    * controller sends, and now and then every other kind */
   static const BYTE ids[16] = { 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 4, 5, 6, 1, 2 };
   unsigned long parses_held = 0, parses_every = 0, reports = 0;
   unsigned burst, failures = 0;
   BYTE rec[3 * 250];

   memset(winraw_joypad_pads, 0, sizeof(winraw_joypad_pads));
   winraw_joypad_init_held();
   if (   !winraw_joypad_add_device(HELD)
       || !winraw_joypad_add_device(EVERY)
       || winraw_joypad_find_pad(HELD)  != 0
       || winraw_joypad_find_pad(EVERY) != 1)
   {
      printf("FAIL: the two controllers did not connect in slots 0 and 1\n");
      return 1;
   }

   /* A flush releases every slot. The next burst can use the order
    * left by the last one, even when it starts with a nonzero index. */
   {
      BYTE packet[] = { 1, 0, 0, 0,  2, 7, 8, 9,  1, 4, 5, 6 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      unsigned first_slot;
      winraw_joypad_take_hid(HELD, packet, 4, 3, NULL);
      first_slot = held->order[0];
      winraw_joypad_parse_held();
      winraw_joypad_take_hid(HELD, packet, 4, 1, NULL);
      if (held->count != 1 || held->order[0] != first_slot
            || held->data[first_slot][0] != 1)
      {
         printf("FAIL: held slot order rebuilt between bursts\n");
         failures++;
      }
      winraw_joypad_parse_held();
   }

   for (burst = 0; burst < 20000 && failures < 5; burst++)
   {
      /* a poll's worth: a thousand a second is 8 a frame at 120 fps
       * and 17 at 60; go past that too */
      unsigned n = 1 + rng() % 40;
      unsigned i;

      for (i = 0; i < n; i++)
      {
         /* one record: usually one report, sometimes several, and now
          * and then one too big to hold */
         DWORD count = (rng() % 10 == 0) ? 2 + rng() % 2 : 1;
         DWORD size  = (rng() % 50 == 0) ? 200 + rng() % 50 : 4 + rng() % 60;
         DWORD c, k;
         unsigned long p0;

         for (c = 0; c < count; c++)
         {
            BYTE *r = rec + c * size;
            for (k = 0; k < size; k++)
               r[k] = (BYTE)rng();
            r[0] = ids[rng() % 16];
         }
         reports += count;

         p0 = parses;
         winraw_joypad_take_hid(HELD, rec, size, count, NULL);
         parses_held += parses - p0;

         p0 = parses;
         for (c = 0; c < count; c++)
            winraw_joypad_parse_hid_report(&winraw_joypad_pads[1],
                  rec + c * size, size);
         parses_every += parses - p0;
      }

      {
         unsigned long p0 = parses;
         winraw_joypad_parse_held();
         parses_held += parses - p0;
      }

      /* what the pad lends the frontend is what its reads say */
      {
         static const uint16_t dirs[4] = {
            HAT_UP_MASK, HAT_DOWN_MASK, HAT_LEFT_MASK, HAT_RIGHT_MASK };
         const input_pad_view_t *v;
         unsigned k, d, off = 0;
         v = winraw_joypad_joypad_view(0);
         for (k = 0; k < 256; k++)
            if ((BIT256_GET(v->buttons, k) != 0)
                  != (winraw_joypad_joypad_button(0, (uint16_t)k) != 0))
               off++;
         for (k = 0; k < 4; k++)
            for (d = 0; d < 4; d++)
               if (((v->hats >> (k * 4 + d)) & 1) != (unsigned)(
                     winraw_joypad_joypad_button(0,
                        (uint16_t)HAT_MAP(k, dirs[d])) != 0))
                  off++;
         for (k = 0; k < INPUT_PAD_VIEW_AXES; k++)
            if (v->axes[k] != (int16_t)(
                     winraw_joypad_joypad_axis(0, AXIS_POS(k))
                   + winraw_joypad_joypad_axis(0, AXIS_NEG(k))))
               off++;
         if (off)
         {
            printf("FAIL burst %u: the lent state differs from the reads"
                  " in %u places\n", burst, off);
            failures++;
         }
      }

      if (!same_state())
      {
         printf("FAIL burst %u (%u records): the newest-only state differs from"
               " parsing every report\n", burst, n);
         failures++;
      }
      if (winraw_joypad_held[0].count)
      {
         printf("FAIL burst %u: reports still held after the poll's parse\n", burst);
         failures++;
      }
   }

   /* Adjacent records in one bulk read. Only the last needs to
    * survive buffer reuse, but both still count as reports read. */
   {
      union { RAWHID hid; BYTE bytes[16]; } next_record;
      BYTE first[] = { 1, 0, 0, 0 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      unsigned long taken = winraw_joypad_reports_taken;
      memset(&next_record, 0, sizeof(next_record));
      next_record.hid.dwSizeHid = 4;
      next_record.hid.dwCount   = 1;
      next_record.hid.bRawData[0] = 1;
      next_record.bytes[offsetof(RAWHID, bRawData) + 1] = 7;
      report_copies = 0;
      winraw_joypad_take_hid(HELD, first, 4, 1, &next_record.hid);
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 1, NULL);
      memset(&next_record, 0, sizeof(next_record));
      if (report_copies != 1 || winraw_joypad_reports_taken != taken + 2
            || held->data[held->order[0]][1] != 7)
      {
         printf("FAIL: adjacent records needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();
   }

   /* The ID determines replacement across records of different sizes.
    * An oversized successor instead flushes the earlier report. */
   {
      union
      {
         RAWHID hid;
         BYTE bytes[sizeof(RAWHID) + WINRAW_JOYPAD_HELD_BYTES];
      } next_record;
      BYTE first[] = { 1, 0, 0, 0 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      unsigned long before;
      memset(&next_record, 0, sizeof(next_record));
      next_record.hid.dwCount     = 1;
      next_record.hid.dwSizeHid   = WINRAW_JOYPAD_HELD_BYTES;
      next_record.hid.bRawData[0] = 1;
      report_copies = 0;
      winraw_joypad_take_hid(HELD, first, sizeof(first), 1, &next_record.hid);
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData,
            next_record.hid.dwSizeHid, 1, NULL);
      if (report_copies != 1 || held->count != 1
            || held->size[held->order[0]] != WINRAW_JOYPAD_HELD_BYTES)
      {
         printf("FAIL: different report sizes needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      before = parses;
      next_record.hid.dwSizeHid++;
      winraw_joypad_take_hid(HELD, first, sizeof(first), 1, &next_record.hid);
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData,
            next_record.hid.dwSizeHid, 1, NULL);
      if (parses != before + 2 || held->count)
      {
         printf("FAIL: oversized successor must parse both reports\n");
         failures++;
      }
   }

   /* The next record replaces IDs 2 and 1 before any new ID can
    * flush the held set. ID 3 must survive reuse of the first packet. */
   {
      union { RAWHID hid; BYTE bytes[24]; } next_record;
      BYTE packet[] = { 1, 0, 0, 0,  2, 0, 0, 0,  3, 7, 0, 0 };
      BYTE updates[] = { 2, 8, 0, 0,  1, 9, 0, 0 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      next_record.hid.dwSizeHid = 4;
      next_record.hid.dwCount   = 2;
      memcpy(next_record.bytes + offsetof(RAWHID, bRawData),
            updates, sizeof(updates));
      report_copies = 0;
      winraw_joypad_take_hid(HELD, packet, 4, 1, &next_record.hid);
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 2, NULL);
      if (report_copies != 2 || held->count != 2
            || held->data[held->order[0]][1] != 8
            || held->data[held->order[1]][1] != 9)
      {
         printf("FAIL: single ID replaced second needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      report_copies = 0;
      winraw_joypad_take_hid(HELD, packet, 4, 2, &next_record.hid);
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 2, NULL);
      if (report_copies != 2 || held->count != 2
            || held->data[held->order[0]][1] != 8
            || held->data[held->order[1]][1] != 9)
      {
         printf("FAIL: reversed pair needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      /* The second report for ID 4 needs no additional slot.
       * ID 1 can still be replaced without flushing ID 3. */
      {
         BYTE repeated[] = { 4, 0, 0, 0,  2, 8, 0, 0,
                             4, 6, 0, 0,  1, 9, 0, 0 };
         next_record.hid.dwCount = 4;
         memcpy(next_record.bytes + offsetof(RAWHID, bRawData),
               repeated, sizeof(repeated));
         report_copies = 0;
         winraw_joypad_take_hid(HELD, packet, 4, 3, &next_record.hid);
         winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 4, NULL);
         if (report_copies != 4 || held->count != 4
               || held->data[held->order[0]][1] != 7
               || held->data[held->order[1]][1] != 8
               || held->data[held->order[2]][1] != 6
               || held->data[held->order[3]][1] != 9)
         {
            printf("FAIL: repeated successor ID needed %u copies\n", report_copies);
            failures++;
         }
         winraw_joypad_parse_held();

         /* With ID 3 already held, the single ID 1 is still
          * replaced before a fifth distinct ID can arrive. */
         winraw_joypad_take_hid(HELD, packet + 8, 4, 1, NULL);
         report_copies = 0;
         winraw_joypad_take_hid(HELD, packet, 4, 1, &next_record.hid);
         winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 4, NULL);
         if (report_copies != 3 || held->count != 4
               || held->data[held->order[0]][1] != 7
               || held->data[held->order[3]][1] != 9)
         {
            printf("FAIL: single ID before repeat needed %u copies\n", report_copies);
            failures++;
         }
         winraw_joypad_parse_held();
         next_record.hid.dwCount = 2;
         memcpy(next_record.bytes + offsetof(RAWHID, bRawData),
               updates, sizeof(updates));
      }

      /* IDs 2 and 4 are already held. Updating 2 cannot flush
       * the full set before the replacement of ID 1 arrives. */
      {
         BYTE prior[] = { 2, 0, 0, 0,  4, 6, 0, 0 };
         BYTE pair[]  = { 1, 0, 0, 0,  3, 7, 0, 0 };
         /* With all four IDs held, a single update to ID 1
          * needs no extra slot before IDs 2 and 1 arrive. */
         winraw_joypad_take_hid(HELD, packet, 4, 3, NULL);
         winraw_joypad_take_hid(HELD, prior + 4, 4, 1, NULL);
         report_copies = 0;
         winraw_joypad_take_hid(HELD, pair, 4, 1, &next_record.hid);
         winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 2, NULL);
         if (report_copies != 2 || held->count != 4
               || held->data[held->order[0]][1] != 7
               || held->data[held->order[1]][1] != 6
               || held->data[held->order[2]][1] != 8
               || held->data[held->order[3]][1] != 9)
         {
            printf("FAIL: full set update needed %u copies\n", report_copies);
            failures++;
         }
         winraw_joypad_parse_held();

         winraw_joypad_take_hid(HELD, prior, 4, 2, NULL);
         report_copies = 0;
         winraw_joypad_take_hid(HELD, pair, 4, 2, &next_record.hid);
         memset(pair, 0, sizeof(pair));
         winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 2, NULL);
         if (report_copies != 3 || held->count != 4
               || held->data[held->order[0]][1] != 6
               || held->data[held->order[1]][1] != 7
               || held->data[held->order[2]][1] != 8
               || held->data[held->order[3]][1] != 9)
         {
            printf("FAIL: replacement after owned ID needed %u copies\n", report_copies);
            failures++;
         }
         winraw_joypad_parse_held();
      }

      report_copies = 0;
      /* One free slot lets ID 4 precede the replacement of ID 1. */
      next_record.hid.bRawData[0] = 4;
      winraw_joypad_take_hid(HELD, packet, 4, 3, &next_record.hid);
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 2, NULL);
      if (report_copies != 4 || held->count != 4
            || held->data[held->order[0]][0] != 2
            || held->data[held->order[1]][1] != 7
            || held->data[held->order[2]][0] != 4
            || held->data[held->order[3]][1] != 9)
      {
         printf("FAIL: replacement after new ID needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      next_record.hid.bRawData[0] = 2;
      report_copies = 0;
      winraw_joypad_take_hid(HELD, packet, 4, 3, &next_record.hid);
      memset(packet, 0, sizeof(packet));
      winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 2, NULL);
      memset(&next_record, 0, sizeof(next_record));
      if (report_copies != 3 || held->count != 3
            || held->data[held->order[0]][1] != 7
            || held->data[held->order[1]][1] != 8
            || held->data[held->order[2]][1] != 9)
      {
         printf("FAIL: reordered replacements needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();
   }

   /* A burst of one ID must not hide a later replacement. */
   {
      union { RAWHID hid; BYTE bytes[32]; } next_record;
      BYTE packet[] = { 1, 0, 0, 0,  3, 7, 0, 0 };
      BYTE updates[] = { 2, 1, 0, 0,  2, 2, 0, 0,  2, 3, 0, 0,
                         2, 8, 0, 0,  1, 9, 0, 0 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      unsigned reports;
      next_record.hid.dwSizeHid = 4;
      next_record.hid.dwCount   = 5;
      memcpy(next_record.bytes + offsetof(RAWHID, bRawData),
            updates, sizeof(updates));
      for (reports = 1; reports <= 2; reports++)
      {
         report_copies = 0;
         winraw_joypad_take_hid(HELD, packet, 4, reports, &next_record.hid);
         winraw_joypad_take_hid(HELD, next_record.hid.bRawData, 4, 5, NULL);
         if (report_copies != reports + 1 || held->count != reports + 1
               || (reports == 2 && held->data[held->order[0]][1] != 7)
               || held->data[held->order[reports - 1]][1] != 8
               || held->data[held->order[reports]][1] != 9)
         {
            printf("FAIL: replacement after burst needed %u copies\n", report_copies);
            failures++;
         }
         winraw_joypad_parse_held();
      }
   }

   /* A run can cross a record boundary. Keep the earlier ID, and
    * flush four distinct IDs before skipping a superseded fifth. */
   {
      union { RAWHID hid; BYTE bytes[16]; } successor;
      BYTE mixed[] = { 2, 7, 8, 9,  1, 0, 0, 0,  1, 4, 5, 6 };
      BYTE prior[] = { 1, 0, 0, 0, 0,  2, 1, 0, 0, 0,  3, 9, 0, 0, 0 };
      BYTE updates[] = { 2, 8, 0, 0,  1, 4, 0, 0 };
      BYTE interleaved[] = { 1, 0, 0, 0,  2, 7, 8, 9,  3, 4, 5, 6,
                             2, 8, 9, 0,  1, 1, 2, 3 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      BYTE full[]  = { 2, 0, 0, 0,  3, 0, 0, 0,  4, 0, 0, 0,
                       5, 0, 0, 0,  1, 0, 0, 0 };
      unsigned long before;
      unsigned owned;
      memset(&successor, 0, sizeof(successor));
      successor.hid.dwSizeHid   = 4;
      successor.hid.dwCount     = 1;
      successor.hid.bRawData[0] = 1;
      report_copies = 0;
      winraw_joypad_take_hid(HELD, mixed, 4, 3, &successor.hid);
      memset(mixed, 0, sizeof(mixed));
      winraw_joypad_take_hid(HELD, successor.hid.bRawData, 4, 1, NULL);
      if (report_copies != 2 || winraw_joypad_held[0].count != 2
            || held->data[held->order[0]][1] != 7)
      {
         printf("FAIL: mixed adjacent records needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      /* ID 1 occupies the first slot but is newest. Its replacement
       * must leave ID 3 before ID 2, even after the caller reuses the bytes. */
      report_copies = 0;
      winraw_joypad_take_hid(HELD, interleaved, 4, 5, &successor.hid);
      memset(interleaved, 0, sizeof(interleaved));
      winraw_joypad_take_hid(HELD, successor.hid.bRawData, 4, 1, NULL);
      if (report_copies != 3 || held->count != 3
            || held->data[held->order[0]][1] != 4
            || held->data[held->order[1]][1] != 8
            || held->data[held->order[2]][0] != 1)
      {
         printf("FAIL: interleaved records needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      /* ID 3 already owns the last slot. Dropping ID 1 must leave
       * those five bytes in place while the four-byte updates arrive. */
      winraw_joypad_take_hid(HELD, prior, 5, 3, NULL);
      owned = held->order[2];
      report_copies = 0;
      winraw_joypad_take_hid(HELD, updates, 4, 2, &successor.hid);
      memset(updates, 0, sizeof(updates));
      winraw_joypad_take_hid(HELD, successor.hid.bRawData, 4, 1, NULL);
      if (report_copies != 2 || held->count != 3
            || held->order[0] != owned || held->size[owned] != 5
            || held->data[owned][1] != 9 || held->data[held->order[1]][1] != 8
            || held->data[held->order[2]][0] != 1)
      {
         printf("FAIL: owned last slot needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();

      before = parses;
      report_copies = 0;
      winraw_joypad_take_hid(HELD, full, 4, 5, &successor.hid);
      if (report_copies || parses != before + 4)
      {
         printf("FAIL: superseded fifth ID needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_take_hid(HELD, successor.hid.bRawData, 4, 1, NULL);
      winraw_joypad_parse_held();
   }

   /* Two runs in one raw input record. The caller reuses the buffer
    * immediately, so the final report of each run must be owned. */
   {
      BYTE packet[] = {
         1, 0, 0, 0,  1, 1, 2, 3,  1, 4, 5, 6,
         2, 0, 0, 0,  2, 7, 8, 9 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      report_copies = 0;
      winraw_joypad_take_hid(HELD, packet, 4, 5, NULL);
      memset(packet, 0, sizeof(packet));
      if (report_copies != 2 || held->count != 2
            || held->data[held->order[0]][1] != 4
            || held->data[held->order[1]][1] != 7)
      {
         printf("FAIL: two report runs needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();
   }

   /* Interleaved IDs replace earlier reports in the same record.
    * The last ID 1 follows ID 2, even though ID 1 arrived first. */
   {
      BYTE packet[] = { 1, 0, 0, 0,  2, 7, 8, 9,  1, 4, 5, 6 };
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      report_copies = 0;
      winraw_joypad_take_hid(HELD, packet, 4, 3, NULL);
      memset(packet, 0, sizeof(packet));
      if (report_copies != 2 || held->count != 2
            || held->data[held->order[0]][1] != 7
            || held->data[held->order[1]][1] != 4)
      {
         printf("FAIL: interleaved reports needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();
   }

   /* A fifth ID flushes the first four while their bytes are still
    * available. Only the fifth report needs to outlive the call. */
   {
      BYTE packet[] = { 1, 1, 2, 3,  2, 4, 5, 6,  3, 7, 8, 9,
                        4, 10, 11, 12,  5, 13, 14, 15 };
      unsigned long before = parses;
      winraw_joypad_held_t *held = &winraw_joypad_held[0];
      report_copies = 0;
      winraw_joypad_take_hid(HELD, packet, 4, 5, NULL);
      memset(packet, 0, sizeof(packet));
      if (report_copies != 1 || parses != before + 4
            || winraw_joypad_held[0].count != 1
            || held->data[held->order[0]][1] != 13)
      {
         printf("FAIL: fifth ID needed %u copies\n", report_copies);
         failures++;
      }
      winraw_joypad_parse_held();
   }

   /* a controller that goes takes what was held for it with it */
   rec[0] = 1;
   winraw_joypad_take_hid(HELD, rec, 4, 1, NULL);
   if (!winraw_joypad_held[0].count)
   {
      printf("FAIL: a report read in bulk was not held\n");
      failures++;
   }
   winraw_joypad_remove_device(HELD);
   if (winraw_joypad_held[0].count)
   {
      printf("FAIL: removing the controller left its held report\n");
      failures++;
   }
   /* and reports for a controller that is not there go nowhere */
   winraw_joypad_take_hid(HELD, rec, 4, 1, NULL);
   winraw_joypad_parse_held();

   if (value_bytes || large_allocations || wrong_pages)
   {
      printf("FAIL: unexpected capability allocation or usage page\n");
      failures++;
   }
   value_caps_count = 7;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_values != 7
         || !winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].heap_values[6].slot != 5
         || value_bytes != 7 * sizeof(winraw_joypad_value_t))
   {
      printf("FAIL: seven value caps allocated %u bytes\n", (unsigned)value_bytes);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   /* The first three axes are vendor usages. The remaining hat and
    * three axes fit inline, including the last descriptor. */
   vendor_values = 3;
   value_bytes   = 0;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_values != 4
         || winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].inline_values[0].usage != 0x39
         || winraw_joypad_pads[0].inline_values[3].slot != 5
         || value_bytes)
   {
      printf("FAIL: four usable values allocated %u bytes\n", (unsigned)value_bytes);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   vendor_values = 2;
   value_bytes   = 0;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_values != 5
         || winraw_joypad_pads[0].heap_values || value_bytes)
   {
      printf("FAIL: five usable values allocated %u bytes\n", (unsigned)value_bytes);
      failures++;
   }
   else
   {
      BYTE report[] = { 2, 0x80, 0, 0 };
      winraw_joypad_take_hid(HELD, report, sizeof(report), 1, NULL);
      winraw_joypad_parse_held();
      if (wrong_pages || winraw_joypad_pads[0].view.axes[2] != -0x7fff
            || WINRAW_HAT(&winraw_joypad_pads[0], 0) != 1)
      {
         printf("FAIL: signed axis or vendor-page hat\n");
         failures++;
      }
   }
   winraw_joypad_remove_device(HELD);

   vendor_values = 1;
   value_bytes   = 0;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_values != 6
         || !winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].heap_values[5].slot != 5
         || value_bytes != 6 * sizeof(winraw_joypad_value_t))
   {
      printf("FAIL: six usable values allocated %u bytes\n", (unsigned)value_bytes);
      failures++;
   }
   winraw_joypad_remove_device(HELD);
   vendor_values = 0;

   /* More descriptors than axis and hat slots, including unused caps. */
   if (trim_bytes)
   {
      printf("FAIL: tried to trim an exact-size or inline array\n");
      failures++;
   }
   value_caps_count = 13;
   button_caps_count = 2;
   report_copies = 0;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_buttons != 9
         || winraw_joypad_pads[0].num_values != 7
         || report_copies > 1
         || trim_bytes != 7 * sizeof(winraw_joypad_value_t)
         || !large_caps || winraw_joypad_pads[0].heap_values != large_caps
         || winraw_joypad_pads[0].heap_values[6].slot != 5)
   {
      printf("FAIL: oversized list used %u copies, trim requested %u bytes\n",
            report_copies, (unsigned)trim_bytes);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   /* Sizing stops at the sixth mapping. The dial and second hat
    * must continue the slot counts, and the third slider is ignored. */
   split_slots = 1;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_values != 8
         || winraw_joypad_pads[0].num_hats != 2
         || !winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].heap_values[0].slot != 6
         || winraw_joypad_pads[0].heap_values[6].slot != 7
         || winraw_joypad_pads[0].heap_values[7].slot != 1)
   {
      printf("FAIL: slider or hat numbering across sizing pass\n");
      failures++;
   }
   split_slots = 0;
   winraw_joypad_remove_device(HELD);

   /* Skip the first descriptor. Every destination now lies entirely
    * before its source, including the first mapped axis. */
   vendor_values = 1;
   report_copies = 0;
   if (!winraw_joypad_add_device(HELD)
         || report_copies || winraw_joypad_pads[0].num_values != 6
         || !winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].heap_values[0].usage != 0x31
         || winraw_joypad_pads[0].heap_values[2].usage != 0x39
         || winraw_joypad_pads[0].heap_values[5].slot != 5)
   {
      printf("FAIL: sparse value list used %u copies\n", report_copies);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   /* The same large descriptor buffer is temporary when only four
    * entries map to controls. No pointer into it may survive setup. */
   vendor_values = 3;
   if (!winraw_joypad_add_device(HELD)
         || large_caps || winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].num_values != 4
         || winraw_joypad_pads[0].inline_values[0].usage != 0x39
         || winraw_joypad_pads[0].inline_values[3].slot != 5)
   {
      printf("FAIL: sparse oversized layout did not release its buffer\n");
      failures++;
   }
   winraw_joypad_remove_device(HELD);
   vendor_values = 0;

   /* Button setup finishes before value setup can reuse the storage. */
   value_bytes = 0;
   button_caps_count = 12;
   value_caps_count  = 7;
   if (!winraw_joypad_add_device(HELD)
         || value_bytes != 7 * sizeof(winraw_joypad_value_t)
         || winraw_joypad_pads[0].num_buttons != 19
         || winraw_joypad_pads[0].btn_usage_page != 0x09
         || winraw_joypad_pads[0].num_values != 7)
   {
      printf("FAIL: mixed capabilities allocated %u bytes\n", (unsigned)value_bytes);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   /* The descriptors fit on the stack, but the seven mapped values
    * need a table. Reuse the button allocation for that table. */
   button_caps_count = 14;
   value_bytes = 0;
   trim_bytes = 0;
   if (!winraw_joypad_add_device(HELD)
         || winraw_joypad_pads[0].num_buttons != 21
         || value_bytes || trim_bytes != 7 * sizeof(winraw_joypad_value_t)
         || !large_caps || winraw_joypad_pads[0].heap_values != large_caps
         || winraw_joypad_pads[0].heap_values[6].slot != 5)
   {
      printf("FAIL: local descriptors needed %u extra bytes\n", (unsigned)value_bytes);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   fail_trim = 1;
   value_bytes = 0;
   if (!winraw_joypad_add_device(HELD)
         || large_caps || value_bytes != 7 * sizeof(winraw_joypad_value_t)
         || !winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].heap_values[6].slot != 5)
   {
      printf("FAIL: local descriptor fallback after failed trim\n");
      failures++;
   }
   fail_trim = 0;
   winraw_joypad_remove_device(HELD);

   vendor_values = 2;
   trim_bytes = 0;
   if (!winraw_joypad_add_device(HELD)
         || large_caps || trim_bytes || winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].num_values != 5)
   {
      printf("FAIL: inline values retained the button buffer\n");
      failures++;
   }
   vendor_values = 0;
   winraw_joypad_remove_device(HELD);

   fail_value_query = 1;
   large_releases = 0;
   if (!winraw_joypad_add_device(HELD)
         || large_caps || large_releases != 1
         || winraw_joypad_pads[0].num_values
         || winraw_joypad_pads[0].num_buttons != 21)
   {
      printf("FAIL: button buffer cleanup after failed value query\n");
      failures++;
   }
   fail_value_query = 0;
   winraw_joypad_remove_device(HELD);

   /* Both lists exceed the stack buffer. The larger value array
    * can hold the buttons until the driver extracts their metadata. */
   value_caps_count  = 16;
   large_allocations = 0;
   if (!winraw_joypad_add_device(HELD)
         || large_allocations != 1
         || winraw_joypad_pads[0].num_buttons != 21
         || winraw_joypad_pads[0].btn_usage_page != 0x09
         || winraw_joypad_pads[0].num_values != 7
         || !winraw_joypad_pads[0].heap_values
         || winraw_joypad_pads[0].heap_values[6].slot != 5)
   {
      printf("FAIL: two large lists used %u allocations\n", large_allocations);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   /* A slightly larger button buffer can serve both queries. */
   value_caps_count  = 13;
   large_allocations = 0;
   trim_bytes = 0;
   fail_trim = 1;
   if (!winraw_joypad_add_device(HELD)
         || large_allocations != 1
         || trim_bytes != 7 * sizeof(winraw_joypad_value_t)
         || winraw_joypad_pads[0].num_buttons != 21
         || winraw_joypad_pads[0].num_values != 7
         || !large_caps || winraw_joypad_pads[0].heap_values != large_caps
         || winraw_joypad_pads[0].heap_values[6].slot != 5)
   {
      printf("FAIL: shared buffer after failed trim (%u allocations)\n",
            large_allocations);
      failures++;
   }
   fail_trim = 0;
   winraw_joypad_remove_device(HELD);
   if (large_caps)
   {
      printf("FAIL: shared capability buffer survived disconnect\n");
      failures++;
   }

   /* Once button metadata is read, shrink its buffer for the
    * value query before compacting it to the seven mapped values. */
   button_caps_count = 64;
   large_allocations = 0;
   button_trims = 0;
   large_releases = 0;
   if (!winraw_joypad_add_device(HELD)
         || large_allocations != 1 || button_trims != 1
         || !large_caps || winraw_joypad_pads[0].heap_values != large_caps
         || winraw_joypad_pads[0].num_buttons != 71
         || winraw_joypad_pads[0].num_values != 7
         || winraw_joypad_pads[0].heap_values[6].slot != 5)
   {
      printf("FAIL: oversized button list used %u allocations\n", large_allocations);
      failures++;
   }
   winraw_joypad_remove_device(HELD);

   /* A failed shrink must not retain the oversized allocation. */
   fail_trim = 1;
   large_allocations = 0;
   button_trims = 0;
   large_releases = 0;
   if (!winraw_joypad_add_device(HELD)
         || large_allocations != 2 || button_trims != 1 || large_releases != 1
         || !large_caps
         || winraw_joypad_pads[0].heap_values != large_caps
         || winraw_joypad_pads[0].num_values != 7)
   {
      printf("FAIL: value setup after failed button trim\n");
      failures++;
   }
   fail_trim = 0;
   winraw_joypad_remove_device(HELD);
   button_caps_count = 14;

   /* A feature report can supply buttons even when the HID button
    * capabilities could not be read. Do not query an unknown page. */
   fail_button_alloc = 1;
   if (!winraw_joypad_add_device(HELD))
      failures++;
   else
   {
      unsigned long before = parses;
      if (!large_caps || winraw_joypad_pads[0].heap_values != large_caps
            || winraw_joypad_pads[0].num_values != 7)
      {
         printf("FAIL: missing values after button allocation failure\n");
         failures++;
      }
      winraw_joypad_pads[0].num_buttons = 19;
      winraw_joypad_take_hid(HELD, rec, 4, 1, NULL);
      winraw_joypad_parse_held();
      if (parses != before)
      {
         printf("FAIL: queried buttons without capabilities\n");
         failures++;
      }
      winraw_joypad_remove_device(HELD);
   }

   if (zeroed_bytes)
   {
      printf("FAIL: setup zeroed %u bytes before filling them\n", (unsigned)zeroed_bytes);
      failures++;
   }
   if (failures)
   {
      printf("FAIL winraw_joypad_newest_test: %u\n", failures);
      return 1;
   }
   printf("   %lu reports in 20000 bursts: %lu parses holding the newest,"
         " %lu parsing every one\n", reports, parses_held, parses_every);
   printf("PASS winraw_joypad_newest_test: the state is the same after every"
         " burst, and lent as its reads say\n");
   return 0;
}
