/* libusb and Gekko run their transports against one synthetic pad
 * state. Serve both the individual getters and the held interface
 * from it. The connection_gate sample exercises the real admission. */
#ifndef SAMPLES_INPUT_HID_SLOT_STUBS_H
#define SAMPLES_INPUT_HID_SLOT_STUBS_H

static input_bits_t fake_pad_buttons;
static int16_t fake_pad_axes[INPUT_PAD_VIEW_AXES];
static unsigned test_button_reads;

static void fake_buttons(void *data, input_bits_t *buttons)
{
   (void)data;
   test_button_reads++;
   *buttons = fake_pad_buttons;
}

static int16_t fake_axis(void *data, unsigned axis)
{
   (void)data;
   return axis < INPUT_PAD_VIEW_AXES ? fake_pad_axes[axis] : 0;
}

void pad_connection_get_buttons(joypad_connection_t *slot,
      unsigned pad, input_bits_t *buttons)
{
   (void)pad;
   fake_buttons(slot, buttons);
}

int16_t pad_connection_get_axis(joypad_connection_t *slot,
      unsigned pad, unsigned axis)
{
   (void)pad;
   return fake_axis(slot, axis);
}

bool pad_connection_acquire(joypad_connection_t *slot)
{
   return slot->iface != NULL;
}

void pad_connection_release(joypad_connection_t *slot)
{
   (void)slot;
}

joypad_connection_t *pad_connection_init(unsigned pads)
{
   static pad_connection_interface_t iface;
   joypad_connection_t *list = (joypad_connection_t*)calloc(pads + 1, sizeof(*list));
   unsigned i;
   iface.get_buttons = fake_buttons;
   iface.get_axis    = fake_axis;
   if (list)
      for (i = 0; i < pads; i++)
         list[i].iface = &iface;
   return list;
}

#endif
