static bool test_escape_down;
static void test_escape_keys(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count, uint32_t *down)
{
   unsigned i;
   (void)data; (void)port; (void)bind;
   for (i = 0; i < count; i++)
      if (test_escape_down && keys[i] == RETROK_ESCAPE)
         down[i >> 5] |= 1u << (i & 31);
}
static void test_escape_poll(void *data) { (void)data; }
static int16_t test_escape_state(void *data, const input_device_driver_t *joy,
      rarch_joypad_info_t *info, const retro_keybind_set *bind,
      unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)data; (void)joy; (void)info; (void)bind; (void)port; (void)index;
   (void)device; (void)id; return 0;
}
static void pix16_escape_test(void)
{
   input_driver_state_t *input = input_state_get_ptr();
   input_driver_t *saved = input->current_driver;
   input_driver_t driver = *saved;
   unsigned i;
   input_bits_t bits;
   struct retro_keybind saved_enable = input_autoconf_binds[0][RARCH_ENABLE_HOTKEY];
   driver.poll = test_escape_poll;
   driver.keys_down = test_escape_keys;
   driver.input_state = test_escape_state;
   input->current_driver = &driver;
   input_driver_set_snapshot_bridge(true);
   for (i = 0; i < 10; i++) { runloop_iterate(); task_queue_check(); }
   /* A controller profile requires its enable button, while Escape
    * is held on another keyboard than the port's pinned keyboard. */
   input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY)->joykey = 31;
   input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY)->joyaxis = AXIS_NONE;
   test_escape_down = true;
   input_driver_poll();
   BIT256_CLEAR_ALL(bits);
   input_driver_collect_system_input(input, config_get_ptr(), &bits);
   CHECK("Escape reaches quit hotkey with a controller enabler", BIT256_GET(bits, RARCH_QUIT_KEY));
   config_get_ptr()->bools.confirm_quit = true;
   CHECK("first Escape requests confirmation", runloop_iterate() != -1);
   CHECK("held Escape does not quit", runloop_iterate() != -1);
   test_escape_down = false;
   for (i = 0; i < 3; i++) runloop_iterate();
   test_escape_down = true;
   CHECK("second Escape quits", runloop_iterate() == -1);
   test_escape_down = false;
   *input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY) = saved_enable;
   input_driver_set_snapshot_bridge(false);
   input->current_driver = saved;
}
