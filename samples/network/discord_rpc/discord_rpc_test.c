/* network/discord.c against its own icon catalog. */
#include <stdio.h>
#include <string.h>

#include "../../../network/discord.c"

static unsigned failures;

#define CHECK(test) do { if (!(test)) { \
   fprintf(stderr, "FAIL line %u: %s\n", (unsigned)__LINE__, #test); \
   failures++; } } while (0)

/* Stand-ins for the frontend. */
const char *path_get(enum rarch_path_type type) { (void)type; return ""; }
bool core_info_get_current_core(core_info_t **core) { *core = NULL; return false; }
playlist_t *playlist_get_cached(void) { return NULL; }
void playlist_get_index_by_path(playlist_t *playlist, const char *path,
      const struct playlist_entry **entry)
{ (void)playlist; (void)path; *entry = NULL; }
char *playlist_get_conf_path(playlist_t *playlist)
{ (void)playlist; return NULL; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return ""; }
static net_driver_state_t net_st;
net_driver_state_t *networking_state_get_ptr(void) { return &net_st; }
int netplay_rooms_parse(const char *buf, size_t len)
{ (void)buf; (void)len; return -1; }
struct netplay_room *netplay_room_get(int index) { (void)index; return NULL; }
void netplay_rooms_free(void) { }
bool netplay_driver_ctl(enum rarch_netplay_ctl_state state, void *data)
{ (void)state; (void)data; return false; }
bool task_push_netplay_crc_scan(uint32_t crc, const char *content,
      const char *subsystem, const char *core, const char *hostname)
{ (void)crc; (void)content; (void)subsystem; (void)core; (void)hostname;
  return false; }
void *task_push_http_transfer(const char *url, bool mute, const char *type,
      retro_task_callback_t cb, void *userdata)
{ (void)url; (void)mute; (void)type; (void)cb; (void)userdata; return NULL; }

static int ci_order(const char *a, const char *b)
{
   while (*a && TOLOWER((unsigned char)*a) == TOLOWER((unsigned char)*b))
   {
      a++;
      b++;
   }
   return TOLOWER((unsigned char)*a) - TOLOWER((unsigned char)*b);
}

static const char *image_for(const char *system_id, const char *databases,
      const char *db_name, const char *path)
{
   core_info_t info;
   memset(&info, 0, sizeof(info));
   info.system_id      = (char*)system_id;
   info.databases_list = databases
      ? string_split(databases, "|") : NULL;
   {
      const char *r = discord_game_image(&discord_state_st, &info,
            db_name, path);
      if (info.databases_list)
         string_list_free(info.databases_list);
      return r;
   }
}

static void test_catalog(void)
{
   size_t i;
   for (i = 1; i < ARRAY_SIZE(discord_icons); i++)
   {
      const char *a = discord_icon_blob + discord_icons[i - 1].key;
      const char *b = discord_icon_blob + discord_icons[i].key;
      CHECK(ci_order(a, b) < 0);
   }
   for (i = 0; i < ARRAY_SIZE(discord_icons); i++)
   {
      CHECK(discord_icons[i].key  < sizeof(discord_icon_blob));
      CHECK(discord_icons[i].stem < sizeof(discord_icon_blob));
      CHECK(discord_icons[i].theme < ARRAY_SIZE(discord_icon_themes));
      CHECK(discord_playlist_icon(discord_icon_blob
               + discord_icons[i].key) == &discord_icons[i]);
   }
}

static void test_native_assets(void)
{
   /* Cores whose own system id is a Discord asset keep it. */
   CHECK(!strcmp(image_for("fb_alpha", "FBNeo - Arcade Games",
               NULL, "x.zip"), "fb_alpha"));
   CHECK(!strcmp(image_for("mame", "MAME 2003-Plus", NULL, "x.zip"),
            "mame"));
   CHECK(!strcmp(image_for("bomberman", "MrBoom", NULL, ""), "bomberman"));
   CHECK(!strcmp(image_for("craft", "Minecraft", NULL, ""), "craft"));
   CHECK(!strcmp(image_for("x", NULL, "FinalBurn Neo.lpl", ""), "fb_alpha"));
   CHECK(!strcmp(image_for("x", NULL, "SNES.LPL", ""), "super_nes"));
}

static void test_urls(void)
{
   CHECK(!strcmp(image_for("x", NULL, "Sega - 32X.lpl", ""),
            DISCORD_XMB_URL "/monochrome/png/Sega%20-%2032X.png"));
   CHECK(!strcmp(image_for("x", NULL, "sega - naomi", ""),
            DISCORD_XMB_URL "/monochrome/png/SEGA%20-%20NAOMI.png"));
   CHECK(!strcmp(image_for("x", NULL, "Atomiswave (alt)", ""),
            DISCORD_XMB_URL "/systematic/png/Atomiswave%20%28alt%29.png"));
   /* Multi-system core: the cartridge extension picks the system. */
   CHECK(!strcmp(image_for("mesen2",
               "Nintendo - Nintendo Entertainment System|"
               "Nintendo - Super Nintendo Entertainment System|"
               "Nintendo - Game Boy Color", NULL, "/r/Game.SFC"),
            "super_nes"));
   CHECK(!strcmp(image_for("mesen2",
               "Nintendo - Nintendo Entertainment System|"
               "Nintendo - Game Boy Color", NULL, "/r/a.gbc"),
            DISCORD_XMB_URL "/monochrome/png/Nintendo%20-%20Game%20Boy%20Color.png"));
   /* Unknown names and unclaimed formats keep the core key. */
   CHECK(!strcmp(image_for("mesen2",
               "Nintendo - Nintendo Entertainment System|"
               "Nintendo - Game Boy Color", "My Faves.lpl", "/r/a.sfc"),
            "mesen2"));
   CHECK(!strcmp(image_for(NULL, NULL, "Sega - 32", ""), "core"));
   CHECK(!strcmp(image_for(NULL, NULL, ".lpl", ""), "core"));
}

int main(void)
{
   test_catalog();
   test_native_assets();
   test_urls();
   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   printf("discord_rpc_test: OK\n");
   return 0;
}
