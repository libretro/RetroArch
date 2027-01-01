/* What cheat_manager.c calls outside itself, for the companion
 * harnesses that link it for real, and a list and a 16-byte core
 * memory to drive the Cheats window without a core. */

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>

#include "../../../cheat_manager.h"
#include "../../../runloop.h"
#include "../../../core.h"
#include "../../../msg_hash.h"
#ifdef HAVE_MENU
#include "../../../menu/menu_input.h"
#endif

static uint8_t stub_memory[16];
static struct retro_memory_descriptor stub_desc;

/* Three cheats, as a loaded file would leave them, and a memory to search */
void companion_cheats_test_seed(void)
{
   static const char *names[3] = { "Alpha", "Beta", "Gamma" };
   unsigned i;
   runloop_state_t *runloop = runloop_state_get_ptr();
   cheat_manager_state_free();
   cheat_manager_realloc(3, CHEAT_HANDLER_TYPE_RETRO);
   for (i = 0; i < 3; i++)
   {
      cheat_manager_state.cheats[i].desc    = strdup(names[i]);
      cheat_manager_state.cheats[i].code    = strdup("");
      cheat_manager_state.cheats[i].address = 0x100 + i;
   }
   strlcpy(cheat_manager_state.current_file, "/cheats/Test Game.cht",
         sizeof(cheat_manager_state.current_file));
   cheat_manager_state.search_bit_size = 3;
   memset(&stub_desc, 0, sizeof(stub_desc));
   stub_desc.flags = RETRO_MEMDESC_SYSTEM_RAM;
   stub_desc.ptr   = stub_memory;
   stub_desc.len   = sizeof(stub_memory);
   runloop->system.mmaps.descriptors     = &stub_desc;
   runloop->system.mmaps.num_descriptors = 1;
}

bool path_dir_is_away(const char *dir)
{
   (void)dir;
   return false;
}

void runloop_msg_save_failed(const char *path)
{
   (void)path;
}

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}

void runloop_frame_work_set(unsigned work, bool on)
{
   (void)work;
   (void)on;
}

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   (void)info;
   return false;
}

bool core_get_system_info(struct retro_system_info *info)
{
   (void)info;
   return false;
}

bool core_set_cheat(retro_ctx_cheat_info_t *info)
{
   (void)info;
   return true;
}

void core_state_changed(void) { }

bool core_reset_cheat(void)
{
   return true;
}

bool input_set_rumble_state(unsigned port, enum retro_rumble_effect e,
      uint16_t strength)
{
   (void)port; (void)e; (void)strength;
   return true;
}

#ifdef HAVE_MENU
/* the menu's typed-value dialogs: a search the menu runs, not these */
bool menu_input_dialog_start(menu_input_ctx_line_t *line)
{
   (void)line;
   return false;
}

void menu_input_dialog_end(void)
{
}
#endif
