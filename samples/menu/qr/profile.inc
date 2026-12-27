/* Exercise the real session, image encoder, scanner and profile importer.
 * Only the frontend state and confirmation UI are stand-ins. */
#include "../../../menu/menu_driver.h"
#include "../../../configuration.h"
#include "../../../version.h"
#include "../../../input/input_driver.h"
#ifdef HAVE_NETWORKING
#include "../../../network/netplay/netplay.h"
#endif
#include "../../../menu/menu_profile_qr.inc"

static settings_t profile_settings;
static runloop_state_t profile_run;
static struct menu_state profile_menu;
static unsigned confirms;

settings_t *config_get_ptr(void) { return &profile_settings; }
runloop_state_t *runloop_state_get_ptr(void) { return &profile_run; }

const char *msg_hash_to_str(enum msg_hash_enums id)
{
   if (id == MSG_PROFILE_QR_PAD)
      return "Port %u";
   if (id == MSG_PROFILE_QR_CONFIRM)
      return "Apply %u changes to %s?";
   return "Profile";
}

int menu_profile_qr_confirm(const char *review)
{
   assert(strstr(review, "Apply "));
   confirms++;
   return 0;
}

void input_config_set_remap_id(unsigned port, unsigned id, unsigned value)
{
   assert(port < MAX_USERS && id < RARCH_ANALOG_BIND_LIST_END);
   profile_settings.uints.input_remap_ids[port][id] = value;
}

void core_option_manager_set_val(core_option_manager_t *opts,
      size_t i, size_t value, bool refresh)
{
   assert(refresh && i < opts->size && value < opts->opts[i].num_values);
   opts->opts[i].index = value;
}

#ifdef PROFILE_QR_SHADERS
static struct video_shader live_shader, edit_shader;
struct video_shader *menu_shader_get(void) { return &edit_shader; }
bool video_shader_driver_get_current_shader(video_shader_ctx_t *out)
{
   out->data = &live_shader;
   return true;
}
void video_shader_driver_set_parameter(struct video_shader *shader,
      unsigned i, float value)
{
   video_shader_param_set(&shader->parameters[i], value);
}
const char *path_basename(const char *path) { return path; }
#endif

#ifdef HAVE_NETWORKING
static net_driver_state_t profile_net;
net_driver_state_t *networking_state_get_ptr(void) { return &profile_net; }
bool netplay_driver_ctl(enum rarch_netplay_ctl_state state, void *data)
{
   return state == RARCH_NETPLAY_CTL_IS_SERVER;
}

static void profile_room_test(void)
{
   struct netplay_room rooms[2] = {0};
   struct menu_row rows[3] = {0};
   menu_ctx_driver_t driver = {0};
   menu_list_t lists = {0};
   menu_rows_t visible = {0};
   menu_rows_t *selection = &visible;
   struct netplay_room *host = &profile_net.host_room;
   host->id = 123;
   host->gamecrc = 987;
   strcpy(host->nickname, "host");
   strcpy(host->address, "192.0.2.1");
   strcpy(host->gamename, "game");
   strcpy(host->corename, "core");
   assert(menu_profile_qr_open(MENU_SETTING_QR_SHARE, MSG_PROFILE_QR_INVITE));
   assert(!strstr(profile_qr.text, host->address));
   profile_qr_close();
   rooms[0] = rooms[1] = *host;
   profile_net.room_list = rooms;
   profile_net.room_count = 2;
   rows[1].type = MENU_SETTINGS_NETPLAY_ROOMS_START;
   rows[2].type = MENU_SETTINGS_NETPLAY_ROOMS_START + 1;
   visible.list = rows;
   visible.size = 3;
   lists.selection_buf = &selection;
   profile_menu.entries.list = &lists;
   profile_menu.driver_ctx = &driver;
   profile_menu.flags = 0;
   assert(!profile_qr_find_room(&profile_menu));
   rooms[0].gamecrc++;
   assert(profile_qr_find_room(&profile_menu) && profile_menu.selection_ptr == 2);
   rooms[1].lan = true;
   assert(!profile_qr_find_room(&profile_menu));
   profile_menu.entries.list = NULL;
   profile_menu.driver_ctx = NULL;
   profile_net.room_list = NULL;
}
#endif

static void profile_test(void)
{
   struct retro_core_option_value vals[] = {{"no", NULL}, {"yes", NULL}};
   struct core_option option = {0};
   core_option_manager_t opts = {0};
   unsigned i, changes;
   unsigned *pad = profile_settings.uints.input_remap_ids[0];
   char saved[2954];
   text = NULL;
#ifdef HAVE_CLIPBOARD_PNG_VISIT
   png_size = 0;
#endif
   for (i = 0; i < RARCH_ANALOG_BIND_LIST_END; i++)
      pad[i] = i;
   pad[0] = 8;
   pad[1] = RARCH_UNMAPPED;
   assert(menu_profile_qr_open(MENU_SETTING_QR_SHARE, 0));
   profile_qr_input(&profile_menu, MENU_ACTION_OK);
   menu_qr_poll();
   profile_qr_input(&profile_menu, MENU_ACTION_CANCEL);
   assert(!menu_qr_active());
   pad[0] = 0;
   pad[1] = 1;
   assert(menu_profile_qr_open(MENU_SETTING_QR_PASTE, 0));
   profile_qr_input(&profile_menu, MENU_ACTION_NOOP);
   assert(menu_qr_active());
   menu_qr_poll();
   profile_qr_input(&profile_menu, MENU_ACTION_NOOP);
   assert(confirms == 1 && !profile_qr.open && pad[0] == 0 && pad[1] == 1);
   assert(strstr(profile_qr.review, "B -> A"));
   profile_qr_apply(&profile_menu);
   assert(pad[0] == 8 && pad[1] == RARCH_UNMAPPED);
   pad[0] = 0;
   profile_qr.port = 1;
   assert(profile_qr_table(false, false, &changes) && strstr(profile_qr.review, "Port 2"));
   profile_qr_apply(&profile_menu);
   assert(profile_settings.uints.input_remap_ids[1][0] == 8 && !pad[0]);
   assert(menu_profile_qr_has_undo(1) && !menu_profile_qr_has_undo(0));
   profile_settings.uints.input_remap_ids[1][0] = 3;
   assert(!menu_profile_qr_open(MENU_SETTING_QR_UNDO, 1));
   assert(profile_settings.uints.input_remap_ids[1][0] == 3);
   profile_settings.uints.input_remap_ids[1][0] = 8;
   assert(menu_profile_qr_open(MENU_SETTING_QR_UNDO, 1));
   profile_qr_apply(&profile_menu);
   assert(!profile_settings.uints.input_remap_ids[1][0] && !menu_profile_qr_has_undo(1));
   profile_qr.port = 0;
   pad[0] = 8;
   assert(profile_qr_table(true, false, NULL));
   pad[0] = 0;
   strcpy(saved, profile_qr.text);
   strcat(profile_qr.text, "!");
   assert(!profile_qr_table(false, true, NULL) && !pad[0]);
   strcpy(profile_qr.text, saved);
   profile_qr.text[strlen(saved)-1] = 0;
   assert(!profile_qr_table(false, true, NULL) && !pad[0]);
   strcpy(profile_qr.text, saved);
   memcpy(profile_qr.text + 15, "FE", 2);
   assert(!profile_qr_table(false, true, NULL) && !pad[0]);

   profile_run.system.info.library_name = "test core";
   option.key = "key";
   option.desc = "option";
   option.vals = vals;
   option.num_values = 2;
   option.index = 1;
   opts.opts = &option;
   opts.size = 1;
   profile_run.core_options = &opts;
   profile_qr.kind = MSG_PROFILE_QR_OPTIONS;
   assert(profile_qr_table(true, false, NULL));
   option.index = 0;
   assert(profile_qr_table(false, false, &changes) && changes == 1);
   profile_run.system.info.library_name = "other";
   assert(!profile_qr_table(false, true, NULL) && !option.index);
   profile_run.system.info.library_name = "test core";
   vals[1].value = "different";
   assert(!profile_qr_table(false, true, NULL) && !option.index);
   vals[1].value = "yes";
   assert(profile_qr_table(false, true, NULL) && option.index == 1);
   assert(profile_qr_table(false, false, &changes) && !changes);
   profile_run.core_options = NULL;
#ifdef PROFILE_QR_SHADERS
   profile_qr.kind = MSG_PROFILE_QR_PARAMS;
   live_shader.num_parameters = edit_shader.num_parameters = 1;
   live_shader.parameters[0].maximum = 1;
   video_shader_param_set(live_shader.parameters, 0.75f);
   assert(profile_qr_table(true, false, NULL));
   video_shader_param_set(live_shader.parameters, 0);
   strcpy(saved, profile_qr.text);
   strcpy(profile_qr.text + 13, "7FC00000");
   assert(!profile_qr_table(false, true, NULL));
   strcpy(profile_qr.text + 13, "40000000");
   assert(!profile_qr_table(false, true, NULL));
   assert(video_shader_param_get(live_shader.parameters) == 0);
   strcpy(profile_qr.text, saved);
   assert(profile_qr_table(false, true, NULL));
   assert(video_shader_param_get(live_shader.parameters) == 0.75f);
   assert(video_shader_param_get(edit_shader.parameters) == 0.75f);
#endif
   assert(menu_profile_qr_open(MENU_SETTING_QR_SHARE, MSG_PROFILE_QR_DIAG));
   assert(strstr(profile_qr.text, "Core: test core"));
   profile_qr_close();
#ifdef HAVE_NETWORKING
   profile_room_test();
#endif
}
