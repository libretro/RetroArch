static bool test_escape_down;
static bool test_escape_r2;
static bool test_escape_direct;
static void test_escape_keys(void *data, unsigned port,
      const uint16_t *keys, const uint8_t *bind, unsigned count, uint32_t *down)
{
   unsigned i;
   (void)data; (void)port; (void)bind;
   for (i = 0; i < count; i++)
      if ((test_escape_down && keys[i] == RETROK_ESCAPE)
            || (test_escape_r2 && keys[i] == RETROK_r))
         down[i >> 5] |= 1u << (i & 31);
}
static void test_escape_poll(void *data) { (void)data; }
static int16_t test_escape_state(void *data, const input_device_driver_t *joy,
      rarch_joypad_info_t *info, const retro_keybind_set *bind,
      unsigned port, unsigned device, unsigned index, unsigned id)
{
   (void)data; (void)joy; (void)info; (void)bind; (void)port; (void)index;
   return device == RETRO_DEVICE_KEYBOARD && id == RETROK_ESCAPE
      && test_escape_direct && test_escape_down;
}
static void pix16_escape_test(void)
{
   input_driver_state_t *input = input_state_get_ptr();
   input_driver_t *saved = input->current_driver;
   input_driver_t driver = *saved;
   unsigned i;
   input_bits_t bits;
   struct retro_keybind saved_r2 = input_config_binds[0][RETRO_DEVICE_ID_JOYPAD_R2];
   struct retro_keybind saved_auto_r2 = input_autoconf_binds[0][RETRO_DEVICE_ID_JOYPAD_R2];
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
   /* A controller button held when the menu opened must not lock out
    * a new press of the keyboard quit key. This reproduced with R2. */
   RETRO_KEYBIND_SET_KEY(input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2), RETROK_r);
   RETRO_KEYBIND_SET_VALID(input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2), true);
   input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2)->joykey = NO_BTN;
   input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2)->joyaxis = AXIS_NONE;
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2)->joykey = NO_BTN;
   input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2)->joyaxis = AXIS_NONE;
   test_escape_r2 = true;
   input_driver_set_wait_input_release(true);
   input_driver_hold_held_input();
   for (i = 0; i < 3; i++) runloop_iterate();
   CHECK("R2 remains captured by release wait", input_driver_waiting_input_release()
         && input->wait_release_mask[0] == (1u << RETRO_DEVICE_ID_JOYPAD_R2));
   test_escape_down = true;
   input_driver_hold_held_input();
   runloop_iterate();
   CHECK("quit held across a transition is captured", BIT256_GET(input->held_bits, RARCH_QUIT_KEY));
   test_escape_down = false;
   for (i = 0; i < 3; i++) runloop_iterate();
   {
      menu_handle_t *menu = menu_state_get_ptr()->driver_data;
      const char *saved_text = menu->menu_state_text;
      menu->menu_state_text = "Escape closes this dialog";
      test_escape_direct = test_escape_down = true;
      input_driver_poll();
      BIT256_CLEAR_ALL(bits);
      input_driver_collect_system_input(input, config_get_ptr(), &bits);
      /* as the runloop takes it: through the hold */
      input_driver_hold_bits(&bits);
      CHECK("dialog Escape does not become Quit", !BIT256_GET(bits, RARCH_QUIT_KEY));
      CHECK("dialog Escape still cancels the dialog", BIT256_GET(bits,
            config_get_ptr()->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B));
      menu->menu_state_text = saved_text;
      test_escape_direct = test_escape_down = false;
      for (i = 0; i < 3; i++) runloop_iterate();
      /* The Escape that closes a dialog is only the dialog's: held on
       * after the dialog has gone, it neither quits nor counts as the
       * first of the two presses confirm_quit asks for. The menu's
       * iterate clears the text, which is the dialog closing. */
      test_escape_direct = true;
      config_get_ptr()->bools.confirm_quit = false;
      menu->menu_state_text = "Escape closes this dialog";
      test_escape_down = true;
      CHECK("dialog Escape closes the dialog", runloop_iterate() != -1);
      menu->menu_state_text = saved_text;
      for (i = 0; i < 4; i++)
         CHECK("dialog Escape held on does not quit", runloop_iterate() != -1);
      test_escape_down = false;
      for (i = 0; i < 3; i++) runloop_iterate();
      config_get_ptr()->bools.confirm_quit = true;
      menu->menu_state_text = "Escape closes this dialog";
      test_escape_down = true;
      runloop_iterate();
      menu->menu_state_text = saved_text;
      for (i = 0; i < 4; i++) runloop_iterate();
      test_escape_down = false;
      for (i = 0; i < 3; i++) runloop_iterate();
      config_get_ptr()->bools.confirm_quit = false;
      test_escape_direct = false;
   }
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
   test_escape_r2 = false;
   *input_config_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2) = saved_r2;
   *input_autoconf_bind_edit(0, RETRO_DEVICE_ID_JOYPAD_R2) = saved_auto_r2;
   *input_autoconf_bind_edit(0, RARCH_ENABLE_HOTKEY) = saved_enable;
   input_driver_set_snapshot_bridge(false);
   input->current_driver = saved;
}
