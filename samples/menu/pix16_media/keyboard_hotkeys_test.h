static bool test_escape_down;
static bool test_escape_r2;
static bool test_escape_direct;
static unsigned test_menu_key;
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
   if (device == RETRO_DEVICE_KEYBOARD && test_menu_key)
      return id == test_menu_key;
   return device == RETRO_DEVICE_KEYBOARD && id == RETROK_ESCAPE
      && test_escape_direct && test_escape_down;
}
/* Each menu and OSK key gives its RetroPad button, swapped OK/Cancel
 * swapping A and B, and nothing else: the frontend's tables are
 * checked against these. */
static void pix16_menu_key_map_test(input_driver_state_t *input)
{
   static const unsigned menu_map[][3] =
   {
      {RETROK_RETURN,    RETRO_DEVICE_ID_JOYPAD_A,      RETRO_DEVICE_ID_JOYPAD_B},
      {RETROK_BACKSPACE, RETRO_DEVICE_ID_JOYPAD_B,      RETRO_DEVICE_ID_JOYPAD_A},
      {RETROK_DELETE,    RETRO_DEVICE_ID_JOYPAD_Y,      RETRO_DEVICE_ID_JOYPAD_Y},
      {RETROK_SLASH,     RETRO_DEVICE_ID_JOYPAD_X,      RETRO_DEVICE_ID_JOYPAD_X},
      {RETROK_SPACE,     RETRO_DEVICE_ID_JOYPAD_START,  RETRO_DEVICE_ID_JOYPAD_START},
      {RETROK_RSHIFT,    RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_SELECT},
      {RETROK_UP,        RETRO_DEVICE_ID_JOYPAD_UP,     RETRO_DEVICE_ID_JOYPAD_UP},
      {RETROK_DOWN,      RETRO_DEVICE_ID_JOYPAD_DOWN,   RETRO_DEVICE_ID_JOYPAD_DOWN},
      {RETROK_LEFT,      RETRO_DEVICE_ID_JOYPAD_LEFT,   RETRO_DEVICE_ID_JOYPAD_LEFT},
      {RETROK_RIGHT,     RETRO_DEVICE_ID_JOYPAD_RIGHT,  RETRO_DEVICE_ID_JOYPAD_RIGHT},
      {RETROK_PAGEUP,    RETRO_DEVICE_ID_JOYPAD_L,      RETRO_DEVICE_ID_JOYPAD_L},
      {RETROK_PAGEDOWN,  RETRO_DEVICE_ID_JOYPAD_R,      RETRO_DEVICE_ID_JOYPAD_R},
      {RETROK_HOME,      RETRO_DEVICE_ID_JOYPAD_L3,     RETRO_DEVICE_ID_JOYPAD_L3},
      {RETROK_END,       RETRO_DEVICE_ID_JOYPAD_R3,     RETRO_DEVICE_ID_JOYPAD_R3},
      {RETROK_ESCAPE,    16,                            16}
   };
   static const unsigned osk_map[][3] =
   {
      {RETROK_RETURN,    RETRO_DEVICE_ID_JOYPAD_A,      RETRO_DEVICE_ID_JOYPAD_B},
      {RETROK_LCTRL,     RETRO_DEVICE_ID_JOYPAD_A,      RETRO_DEVICE_ID_JOYPAD_B},
      {RETROK_RCTRL,     RETRO_DEVICE_ID_JOYPAD_A,      RETRO_DEVICE_ID_JOYPAD_B},
      {RETROK_UP,        RETRO_DEVICE_ID_JOYPAD_UP,     RETRO_DEVICE_ID_JOYPAD_UP},
      {RETROK_DOWN,      RETRO_DEVICE_ID_JOYPAD_DOWN,   RETRO_DEVICE_ID_JOYPAD_DOWN},
      {RETROK_LEFT,      RETRO_DEVICE_ID_JOYPAD_LEFT,   RETRO_DEVICE_ID_JOYPAD_LEFT},
      {RETROK_RIGHT,     RETRO_DEVICE_ID_JOYPAD_RIGHT,  RETRO_DEVICE_ID_JOYPAD_RIGHT},
      {RETROK_PAGEUP,    RETRO_DEVICE_ID_JOYPAD_L,      RETRO_DEVICE_ID_JOYPAD_L},
      {RETROK_PAGEDOWN,  RETRO_DEVICE_ID_JOYPAD_R,      RETRO_DEVICE_ID_JOYPAD_R},
      {RETROK_ESCAPE,    RETRO_DEVICE_ID_JOYPAD_SELECT, RETRO_DEVICE_ID_JOYPAD_SELECT}
   };
   struct menu_state *menu_st = menu_state_get_ptr();
   settings_t *settings       = config_get_ptr();
   bool saved_swap            = settings->bools.input_menu_swap_ok_cancel_buttons;
   unsigned osk, swap, i;
   bool keys_match            = true;
   input_bits_t bits;
   for (osk = 0; osk < 2; osk++)
   {
      if (osk)
         menu_st->flags |=  MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
      for (swap = 0; swap < 2; swap++)
      {
         unsigned count = osk ? ARRAY_SIZE(osk_map) : ARRAY_SIZE(menu_map);
         settings->bools.input_menu_swap_ok_cancel_buttons = swap != 0;
         for (i = 0; i < count; i++)
         {
            const unsigned *row = osk ? osk_map[i] : menu_map[i];
            uint32_t want       = row[1 + swap] < 16
               ? (UINT32_C(1) << row[1 + swap]) : 0;
            test_menu_key       = row[0];
            input_driver_poll();
            BIT256_CLEAR_ALL(bits);
            input_driver_collect_system_input(input, settings, &bits);
            if ((bits.data[0] & 0xFFFF) != want)
            {
               printf("key %u (osk %u swap %u): 0x%04x, want 0x%04x\n",
                     row[0], osk, swap,
                     (unsigned)(bits.data[0] & 0xFFFF), (unsigned)want);
               keys_match = false;
            }
         }
      }
      menu_st->flags &= ~MENU_ST_FLAG_INP_DLG_KB_DISPLAY;
   }
   test_menu_key = 0;
   settings->bools.input_menu_swap_ok_cancel_buttons = saved_swap;
   CHECK("menu and OSK keys give their RetroPad buttons", keys_match);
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
   pix16_menu_key_map_test(input);
   for (i = 0; i < 3; i++) runloop_iterate();
   {
      /* A held key is a press on its first frame only: the runloop's
       * newly-down bits. Let go and pressed again, it is another.
       * Count presses in the system management window. */
      pix16_t *pix        = (pix16_t*)menu_state_get_ptr()->userdata;
      bool manage_had     = pix->mg_open;
      bool boot_had       = pix->boot_active;
      bool swirl_had      = pix->swirl_active;
      unsigned sel_had    = pix->mg_sel;
      bool order_had      = pix->order_open;
      pix->order_open     = true;
      pix->mg_open        = true;
      pix->boot_active    = false;
      pix->swirl_active   = false;
      pix->mg_sel         = 0;
      test_menu_key       = RETROK_DOWN;
      for (i = 0; i < 4; i++) runloop_iterate();
      test_menu_key       = 0;
      for (i = 0; i < 3; i++) runloop_iterate();
      CHECK("held Down is one press", pix->mg_sel == 1);
      test_menu_key       = RETROK_DOWN;
      runloop_iterate();
      test_menu_key       = 0;
      for (i = 0; i < 3; i++) runloop_iterate();
      CHECK("pressed again, Down is another", pix->mg_sel == 2);
      pix->order_open     = order_had;
      pix->mg_open        = manage_had;
      pix->boot_active    = boot_had;
      pix->swirl_active   = swirl_had;
      pix->mg_sel         = sel_had;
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
