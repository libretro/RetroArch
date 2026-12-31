/* Shipping connection admission, retirement and reuse with a reader
 * paused immediately after its atomic claim. A retirement waiting on
 * that reader must park, not spin: CONNECTION_GATE_TEST_NO_PARK takes
 * the eventcount away, and the test must fail. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rthreads/rthreads.h>
#include <retro_timers.h>
#include <rthreads/retro_eventcount.h>
#include "input/input_driver.h"
#include "input/connect/joypad_connection.h"

static retro_atomic_int_t *blocked_gate;
static retro_atomic_int_t claim_entered, claim_resume;

static int claim_add(retro_atomic_int_t *p, int value)
{
   int state = retro_atomic_fetch_add_int(p, value);
   if (p == blocked_gate)
   {
      retro_atomic_store_release_int(&claim_entered, 1);
      while (!retro_atomic_load_acquire_int(&claim_resume))
         sthread_yield();
   }
   return state;
}
/* The yields the connection code makes while it waits. */
static retro_atomic_int_t gate_yields;
static void gate_yield(void)
{
   retro_atomic_fetch_add_int(&gate_yields, 1);
   sthread_yield();
}
#undef retro_atomic_fetch_add_int
#define retro_atomic_fetch_add_int(p, value) claim_add(p, value)
#define sthread_yield() gate_yield()
#ifdef CONNECTION_GATE_TEST_NO_PARK
#define retro_eventcount_init(ec) ((void)(ec), false)
#endif
#include "../../../input/connect/joypad_connection.c"
#undef sthread_yield
#include "../../../input/drivers_hid/usb_hid_state.h"

static bool ignored;
static unsigned ignore_checks, connects;

bool input_device_ignored(uint16_t vid, uint16_t pid)
{
   (void)vid; (void)pid;
   ignore_checks++;
   return ignored;
}

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
bool input_autoconfigure_disconnect(unsigned port, const char *name)
{ (void)port; (void)name; return true; }
void input_pad_connect(unsigned port, input_device_driver_t *driver)
{ (void)port; (void)driver; connects++; }

pad_connection_interface_t pad_connection_wii, pad_connection_wiiupro,
   pad_connection_ps3, pad_connection_ps4, pad_connection_ps5,
   pad_connection_ps5_edge, pad_connection_switch_pro,
   pad_connection_switch2_pro,
   pad_connection_snesusb,
   pad_connection_nesusb, pad_connection_wiiugca, pad_connection_ps2adapter,
   pad_connection_psxadapter, pad_connection_retrode,
   pad_connection_ps4_hori_mini, pad_connection_kade,
   pad_connection_dragonrise, pad_connection_8bitdo_sn30_pro,
   pad_connection_8bitdo_sf30_pro, pad_connection_ps3_shanwan,
   pad_connection_8bitdo_pro_2, pad_connection_8bitdo_pro_3,
   pad_connection_8bitdo_ultimate_2, pad_connection_8bitdo_ultimate_2c,
   pad_connection_8bitdo_ultimate_3, pad_connection_ps5_third_party,
   pad_connection_switch_pro_n64, pad_connection_ps4_third_party,
   pad_connection_ps4_razer, pad_connection_ps4_no_output,
   pad_connection_gamecube_pc;

static int payload;
static retro_atomic_int_t destroyed, stop, bad_reads;
static int bound_mask;
static unsigned button_reads, axis_reads;

#define CHECK(c, msg) do { if (!(c)) { \
   fprintf(stderr, "FAIL: %s\n", msg); exit(1); } } while (0)

static void *fake_init(void *data, uint32_t slot, hid_driver_t *driver)
{
   (void)data; (void)slot; (void)driver;
   payload = 42;
   return &payload;
}
static void fake_deinit(void *data)
{
   *(int*)data = 0;
   retro_atomic_fetch_add_int(&destroyed, 1);
}
static void fake_rumble(void *data, enum retro_rumble_effect effect,
      uint16_t strength)
{ (void)data; (void)effect; (void)strength; }
static int16_t fake_axis(void *data, unsigned axis)
{ (void)axis; return (int16_t)*(int*)data; }

static pad_connection_interface_t fake_iface;
static joypad_connection_entry_t entry;

static void *reject_init(void *data, uint32_t index, hid_driver_t *driver)
{
   (void)data; (void)index; (void)driver;
   return NULL;
}

static int8_t ready(void *data, int index)
{
   (void)data;
   return index == 0 ? PAD_CONNECT_READY : 0;
}

static void *reject_pad(void *data, int index, joypad_connection_t *slot)
{
   (void)data; (void)index; (void)slot;
   return NULL;
}

static void check_vacant(joypad_connection_t *slot, const char *why)
{
   CHECK(!slot->connected && !pad_connection_acquire(slot), why);
   CHECK(pad_connection_find_vacant_pad(slot) == 0, why);
   pad_connection_release_slot(slot);
}

static unsigned told_player;
static void remember_player(void *data, unsigned player)
{
   CHECK(data == &payload, "wrong player target");
   told_player = player;
}

static joypad_connection_t *ports[2];
static int values[2];

static int8_t port_status(void *data, int index)
{
   (void)data;
   return ports[index] ? PAD_CONNECT_BOUND : PAD_CONNECT_READY;
}

static void *bind_port(void *data, int index, joypad_connection_t *slot)
{
   (void)data;
   ports[index] = slot;
   return &values[index];
}

static void unbind_port(void *data)
{
   ports[data == &values[1]] = NULL;
}

static joypad_connection_t *bound_port(void *data, int index)
{
   (void)data;
   return ports[index];
}

static void check_registration(void)
{
   pad_connection_interface_t iface = {0};
   joypad_connection_t *list = pad_connection_init(2);
   CHECK(pad_connection_layout(VID_SONY, PID_SONY_DS4, "Wireless Controller")
         == INPUT_LAYOUT_HID_PS4, "DualShock 4 layout missing");
   CHECK(pad_connection_layout(SWAP_IF_BIG(0x0079), SWAP_IF_BIG(0x181b), NULL)
         == INPUT_LAYOUT_HID_PS4, "third party PS4 layout missing");
   CHECK(pad_connection_layout(VID_SONY, PID_SONY_DS3, NULL) == INPUT_LAYOUT_HID_PS3
         && pad_connection_layout(VID_SONY, PID_SONY_DS3, "ShanWan") == INPUT_LAYOUT_HID_PS3,
         "DS3 pressure layout missing");
   CHECK(pad_connection_layout(VID_SONY, PID_SONY_DS5, "Wireless Controller") == INPUT_LAYOUT_HID_PS5
         && pad_connection_layout(VID_SONY, PID_SONY_DS5_EDGE, NULL) == INPUT_LAYOUT_HID_PS5
         && pad_connection_layout(SWAP_IF_BIG(0x0e6f), SWAP_IF_BIG(0x0209), NULL)
            == INPUT_LAYOUT_HID_PS5, "DualSense layout missing");
   CHECK(pad_connection_layout(VID_HORI_1, PID_HORI_MINI_WIRED_PS4, NULL)
         == INPUT_LAYOUT_HID_HORI_MINI, "HORI Mini layout missing");
   CHECK(pad_connection_layout(VID_NINTENDO, PID_NINTENDO_SWITCH_PRO, NULL) == INPUT_LAYOUT_HID_SWITCH
         && pad_connection_layout(VID_NINTENDO, PID_NINTENDO_SWITCH2_PRO, NULL) == INPUT_LAYOUT_HID_SWITCH
         && pad_connection_layout(VID_NINTENDO, SWAP_IF_BIG(0x2019), NULL) == INPUT_LAYOUT_HID_SWITCH,
         "Switch layout missing");
   CHECK(pad_connection_layout(VID_8BITDO, PID_8BITDO_SN30_PRO_BT, NULL) == INPUT_LAYOUT_HID_8BITDO
         && pad_connection_layout(VID_8BITDO, PID_8BITDO_PRO_2, NULL) == INPUT_LAYOUT_HID_8BITDO,
         "8BitDo layout missing");
   CHECK(pad_connection_layout(SWAP_IF_BIG(0x0079), SWAP_IF_BIG(0x1843), NULL) == INPUT_LAYOUT_HID_RETROPAD
         && pad_connection_layout(VID_PCS, PID_PCS_PS2PSX, NULL) == INPUT_LAYOUT_HID_RETROPAD
         && pad_connection_layout(VID_PCS, PID_PCS_PSX2PS3, NULL) == INPUT_LAYOUT_HID_RETROPAD,
         "adapter layout missing");
   CHECK(pad_connection_layout(0, 0, "Wireless Controller") == INPUT_LAYOUT_NONE
         && pad_connection_layout(VID_NINTENDO, SWAP_IF_BIG(0x2007), "Joy-Con (R)")
            == INPUT_LAYOUT_NONE, "unrecognized controller acquired a layout");
   CHECK(list, "registration list allocation failed");
   iface.set_player = remember_player;
   pad_connection_set_player(list, 3);
   pad_connection_pad_register(list, &iface, &payload, NULL, NULL, SLOT_AUTO);
   CHECK(told_player == 3, "registered pad missed its slot's player");
   pad_connection_pad_deregister(list, &iface, &payload);
   check_vacant(list, "nameless pad kept its slot");
   iface.set_player = NULL;
   iface.multi_pad = true;
   iface.max_pad = 2;
   iface.status = port_status;
   iface.pad_init = bind_port;
   iface.pad_deinit = unbind_port;
   iface.joypad = bound_port;
   CHECK(pad_connection_find_vacant_pad(list) == 0, "could not reserve slot");
   pad_connection_pad_register(list, &iface, NULL, NULL, NULL, 0);
   CHECK(ports[0] == list && ports[1] == list + 1,
         "two ports claimed the same reserved slot");
   pad_connection_pad_refresh(list, &iface, NULL, NULL, NULL);
   CHECK(!ports[0] && !ports[1], "refresh left disconnected ports bound");
   pad_connection_pad_refresh(list, &iface, NULL, NULL, NULL);
   CHECK(ports[0] == list && ports[1] == list + 1, "ports failed to rebind");
   pad_connection_pad_deregister(list, &iface, NULL);
   CHECK(!ports[0] && !ports[1], "adapter removal left ports bound");
   pad_connection_destroy(list);
}

static void check_admission(joypad_connection_t *slot)
{
   pad_connection_interface_t multi;
   joypad_connection_entry_t *sony;
   ignored = true;
   CHECK(pad_connection_pad_init_entry(slot, &entry, NULL, NULL) == -1,
         "ignored entry accepted");
   check_vacant(slot, "ignored entry took the slot");
   ignored = false;

   fake_iface.init = reject_init;
   CHECK(pad_connection_pad_init_entry(slot, &entry, NULL, NULL) == -1,
         "failed handler accepted");
   check_vacant(slot, "failed handler kept the slot");
   fake_iface.init = fake_init;

   memset(&multi, 0, sizeof(multi));
   multi.multi_pad = true;
   multi.max_pad   = 2;
   multi.status    = ready;
   multi.pad_init  = reject_pad;
   pad_connection_pad_register(slot, &multi, NULL, NULL, NULL, SLOT_AUTO);
   check_vacant(slot, "failed registration kept the slot");
   pad_connection_pad_refresh(slot, &multi, NULL, NULL, NULL);
   check_vacant(slot, "failed refresh kept the slot");
   CHECK(!connects, "failed pad announced to the frontend");

   sony = find_connection_entry(VID_SONY, PID_SONY_DS3, NULL);
   CHECK(sony && sony->iface == &pad_connection_ps3, "missing Sony name");
   CHECK(!find_connection_entry(VID_NINTENDO, PID_NINTENDO_PRO, NULL),
         "missing Nintendo name matched a handler");
   pad_connection_ps3.init = reject_init;
   ignore_checks = 0;
   CHECK(pad_connection_pad_init(slot, "", sony->vid, sony->pid,
            NULL, NULL) == -1, "failed named handler accepted");
   CHECK(ignore_checks == 1, "ignore list read more than once");
   check_vacant(slot, "failed named handler kept the slot");

   /* A driver can still handle an unmatched device itself. */
   CHECK(pad_connection_pad_init(slot, NULL, 0, 0, &payload, NULL) == 0,
         "unmatched device refused");
   CHECK(!slot->iface && slot->data == &payload && pad_connection_acquire(slot),
         "unmatched device not available to the driver");
   pad_connection_release(slot);
   pad_connection_pad_deinit(slot, 0);
}

static void publish(joypad_connection_t *slot)
{
   CHECK(pad_connection_pad_init_entry(slot, &entry, NULL, NULL) == 0,
         "slot was not reusable");
}
static void bound_buttons(void *data, input_bits_t *buttons)
{
   CHECK(*(int*)data == 42, "button reader lost its payload");
   button_reads++;
   BIT256_CLEAR_ALL_PTR(buttons);
   BIT256_SET_PTR(buttons, 255);
}

static int16_t bound_axis(void *data, unsigned axis)
{
   CHECK(*(int*)data == 42, "axis reader lost its payload");
   axis_reads++;
   return axis == 15 ? -32768 : 16385;
}

/* The owner closes admission while the first read is paused. The
 * complete mask must still come from that pad, including both axes. */
static void reader(void *data)
{
   rarch_joypad_info_t info = {0};
   uint16_t keys[RARCH_FIRST_CUSTOM_BIND];
   uint32_t axes[RARCH_FIRST_CUSTOM_BIND];
   unsigned i;
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      keys[i] = NO_BTN;
      axes[i] = AXIS_NONE;
   }
   info.axis_threshold = 0.5f;
   keys[0] = 255;
   axes[0] = AXIS_POS(1); /* suppressed by the button */
   axes[1] = AXIS_POS(0);
   axes[2] = AXIS_NEG(0);
   axes[3] = AXIS_POS(0);
   axes[4] = AXIS_NEG(15);
   axes[5] = AXIS_POS(16);
   keys[6] = 1;
   bound_mask = usb_hid_bound_state((joypad_connection_t*)data, &info,
         keys, axes);
}
static void retire(void *data)
{
   pad_connection_pad_deinit((joypad_connection_t*)data, 0);
}
static retro_atomic_int_t idle_calls;
static void check_idle(void *data)
{
   if (*(int*)data != 42)
      retro_atomic_fetch_add_int(&bad_reads, 1);
   retro_atomic_fetch_add_int(&idle_calls, 1);
}

static void read_many(void *data)
{
   joypad_connection_t *slot = (joypad_connection_t*)data;
   while (!retro_atomic_load_acquire_int(&stop))
   {
      int value = pad_connection_get_axis(slot, 0, 0);
      pad_connection_idle(slot);
      if (value != 0 && value != 42)
         retro_atomic_fetch_add_int(&bad_reads, 1);
      /* as a reader does, between reads: four spinning without a break
       * on two cores keep the gate from ever being seen empty, and the
       * retirement waiting for that starves */
      sthread_yield();
   }
}

int main(void)
{
   joypad_connection_t *slot;
   sthread_t *r, *owner, *readers[4];
   unsigned i;
   fake_iface.init       = fake_init;
   fake_iface.deinit     = fake_deinit;
   fake_iface.set_rumble = fake_rumble;
   fake_iface.get_axis   = fake_axis;
   entry.iface           = &fake_iface;
   slot = pad_connection_init(1);
   CHECK(slot, "allocation failed");
   check_admission(slot);
   CHECK(!pad_connection_acquire(slot), "closed slot admitted a reader");
   publish(slot);

   fake_iface.get_buttons = bound_buttons;
   fake_iface.get_axis    = bound_axis;
   blocked_gate = &slot->gate;
   r = sthread_create(reader, slot);
   CHECK(r, "reader creation failed");
   while (!retro_atomic_load_acquire_int(&claim_entered)) sthread_yield();
   owner = sthread_create(retire, slot);
   CHECK(owner, "owner creation failed");
   while (retro_atomic_load_acquire_int(&slot->gate) & CONNECTION_LIVE)
      sthread_yield();
   /* the owner waits on the reader for a while: parked, not spinning */
   retro_sleep(50);
   printf("retirement waiting on a reader: %d yields in 50 ms\n",
         retro_atomic_load_acquire_int(&gate_yields));
   CHECK(retro_atomic_load_acquire_int(&gate_yields) < 8,
         "retirement spun waiting for its reader");
   CHECK(!retro_atomic_load_acquire_int(&destroyed),
         "retirement destroyed an admitted reader's payload");
   retro_atomic_store_release_int(&claim_resume, 1);
   sthread_join(r);
   sthread_join(owner);
   CHECK(bound_mask == 27, "retirement split a bound read across slots");
   CHECK(button_reads == 1 && axis_reads == 2, "repeated bound input read");
   CHECK(retro_atomic_load_acquire_int(&destroyed) == 1,
         "admitted reader did not finish before destruction");

   retro_atomic_store_release_int(&claim_entered, 0);
   retro_atomic_store_release_int(&claim_resume, 0);
   r = sthread_create(reader, slot);
   CHECK(r, "rejected reader creation failed");
   while (!retro_atomic_load_acquire_int(&claim_entered)) sthread_yield();
   publish(slot);
   CHECK(retro_atomic_load_acquire_int(&slot->gate)
         == CONNECTION_LIVE + CONNECTION_USER,
         "publication overwrote a rejected reader's outstanding claim");
   retro_atomic_store_release_int(&claim_resume, 1);
   sthread_join(r);
   blocked_gate = NULL;
   CHECK(!bound_mask && button_reads == 1 && axis_reads == 2,
         "rejected mask read reached a replacement pad");
   CHECK(retro_atomic_load_acquire_int(&slot->gate) == CONNECTION_LIVE,
         "old rejected reader corrupted the reused gate");
   fake_iface.get_axis = fake_axis;
   CHECK(usb_hid_bound_axis(slot, 0, AXIS_POS(0)) == 42,
         "reused slot lost its axis");
   CHECK(pad_connection_acquire(slot), "reused slot rejected a new reader");
   pad_connection_release(slot);
   pad_connection_pad_deinit(slot, 0);

   fake_iface.idle = check_idle;
   fake_iface.set_rumble = NULL;
   publish(slot);
   pad_connection_idle(slot);
   pad_connection_pad_deinit(slot, 0);
   pad_connection_idle(slot);
   CHECK(retro_atomic_load_acquire_int(&idle_calls) == 1,
         "idle did not run exactly once on the live slot");
   for (i = 0; i < 4; i++)
   {
      readers[i] = sthread_create(read_many, slot);
      CHECK(readers[i], "stress reader creation failed");
   }
   for (i = 0; i < 1000; i++)
   {
      publish(slot);
      sthread_yield();
      pad_connection_pad_deinit(slot, 0);
   }
   retro_atomic_store_release_int(&stop, 1);
   for (i = 0; i < 4; i++) sthread_join(readers[i]);
   CHECK(!retro_atomic_load_acquire_int(&bad_reads), "reader saw invalid payload");
   CHECK(!retro_atomic_load_acquire_int(&slot->gate), "closed gate leaked readers");
   pad_connection_destroy(slot);
   check_registration();
   puts("PASS connection gate: admitted retirement, rejected reuse, concurrent churn");
   return 0;
}
