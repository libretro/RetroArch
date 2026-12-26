/* network/discord.c: its icon catalog, and its RPC against a local
 * stand-in for the Discord client. */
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
   info.databases = (char*)databases;
   return discord_game_image(&discord_state_st, &info, db_name, path);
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

#ifndef _WIN32
/* A Discord client stand-in on a local socket, driven in lockstep. */
static int ipc_server = -1;
static int ipc_peer   = -1;
static char ipc_dir[64];

static unsigned ready_calls;
static char     ready_name[64];
static unsigned join_requests;
static char     join_request_id[32];
static char     join_request_name[64];
static char     join_secret[64];
static int      error_code;
static char     error_text[64];

static void on_ready(const DiscordUser *u)
{
   ready_calls++;
   strlcpy(ready_name, u->username, sizeof(ready_name));
}
static void on_join_request(const DiscordUser *u)
{
   join_requests++;
   strlcpy(join_request_id, u->userId, sizeof(join_request_id));
   strlcpy(join_request_name, u->username, sizeof(join_request_name));
}
static void on_join(const char *secret)
{
   strlcpy(join_secret, secret, sizeof(join_secret));
}
static void on_error(int code, const char *msg)
{
   error_code = code;
   strlcpy(error_text, msg, sizeof(error_text));
}

static bool ipc_send(uint32_t opcode, const char *json)
{
   struct discord_frame_header hdr;
   hdr.opcode = opcode;
   hdr.length = (uint32_t)strlen(json);
   return write(ipc_peer, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr)
       && write(ipc_peer, json, hdr.length) == (ssize_t)hdr.length;
}

/* Reads one frame the client sent, or returns false if none is there. */
static bool ipc_recv(uint32_t *opcode, char *buf, size_t len)
{
   struct discord_frame_header hdr;
   if (recv(ipc_peer, &hdr, sizeof(hdr), MSG_DONTWAIT)
         != (ssize_t)sizeof(hdr) || hdr.length >= len)
      return false;
   if (recv(ipc_peer, buf, hdr.length, MSG_WAITALL) != (ssize_t)hdr.length)
      return false;
   buf[hdr.length] = '\0';
   *opcode         = hdr.opcode;
   return true;
}

static void ipc_poll(void)
{
   Discord_UpdateConnection();
   Discord_RunCallbacks();
}

static void ipc_pump(void)
{
   discord_next_connect_ms = 0;
   ipc_poll();
}

static bool ipc_setup(void)
{
   struct sockaddr_un addr;

   strlcpy(ipc_dir, "/tmp/discord_rpc_XXXXXX", sizeof(ipc_dir));
   if (!mkdtemp(ipc_dir))
      return false;
   setenv("XDG_RUNTIME_DIR", ipc_dir, 1);

   memset(&addr, 0, sizeof(addr));
   addr.sun_family = AF_UNIX;
   snprintf(addr.sun_path, sizeof(addr.sun_path),
         "%s/discord-ipc-0", ipc_dir);
   ipc_server = socket(AF_UNIX, SOCK_STREAM, 0);
   return ipc_server >= 0
       && fcntl(ipc_server, F_SETFL, O_NONBLOCK) == 0
       && bind(ipc_server, (struct sockaddr*)&addr, sizeof(addr)) == 0
       && listen(ipc_server, 1) == 0;
}

static void ipc_teardown(void)
{
   char path[128];
   Discord_Shutdown();
   if (ipc_peer >= 0)
      close(ipc_peer);
   if (ipc_server >= 0)
      close(ipc_server);
   snprintf(path, sizeof(path), "%s/discord-ipc-0", ipc_dir);
   unlink(path);
   rmdir(ipc_dir);
}

static void test_ipc(void)
{
   static char buf[DISCORD_MAX_RPC_FRAMESIZE];
   DiscordEventHandlers handlers;
   DiscordRichPresence  presence;
   uint32_t             op;
   unsigned             subscribes = 0;
   unsigned             resent     = 0;

   if (!ipc_setup())
   {
      CHECK(!"ipc setup");
      return;
   }

   memset(&handlers, 0, sizeof(handlers));
   handlers.ready       = on_ready;
   handlers.joinGame    = on_join;
   handlers.errored     = on_error;
   handlers.joinRequest = on_join_request;
   Discord_Initialize("1234", &handlers, 0, NULL);

   /* Handshake */
   ipc_pump();
   ipc_peer = accept(ipc_server, NULL, NULL);
   CHECK(ipc_peer >= 0);
   CHECK(ipc_recv(&op, buf, sizeof(buf)));
   CHECK(op == DISCORD_OP_HANDSHAKE);
   CHECK(strstr(buf, "\"client_id\":\"1234\"") != NULL);

   /* READY, with an escaped name decoded into place. The reply is read
    * at the next poll, not at the next connection attempt. */
   discord_next_connect_ms = discord_now_ms() + 60000;
   CHECK(ipc_send(DISCORD_OP_FRAME, "{\"cmd\":\"DISPATCH\",\"data\":"
            "{\"v\":1,\"user\":{\"id\":\"42\",\"username\":\"al\\\"ice\","
            "\"discriminator\":\"0\",\"avatar\":\"a1\"}},"
            "\"evt\":\"READY\",\"nonce\":null}"));
   ipc_poll();
   CHECK(ready_calls == 1);
   CHECK(!strcmp(ready_name, "al\"ice"));

   /* The subscriptions are sent once connected */
   ipc_pump();
   while (ipc_recv(&op, buf, sizeof(buf)))
   {
      CHECK(op == DISCORD_OP_FRAME);
      CHECK(strstr(buf, "\"cmd\":\"SUBSCRIBE\"") != NULL);
      subscribes++;
   }
   CHECK(subscribes == 2);

   /* Presence goes out as built */
   memset(&presence, 0, sizeof(presence));
   presence.state         = "Playing";
   presence.largeImageKey = DISCORD_XMB_URL "/monochrome/png/Sega%20-%2032X.png";
   Discord_UpdatePresence(&presence);
   ipc_pump();
   CHECK(ipc_recv(&op, buf, sizeof(buf)));
   CHECK(op == DISCORD_OP_FRAME);
   CHECK(strstr(buf, "\"cmd\":\"SET_ACTIVITY\"") != NULL);
   CHECK(strstr(buf, "\"large_image\":\"" DISCORD_XMB_URL
            "/monochrome/png/Sega%20-%2032X.png\"") != NULL);
   ipc_pump();
   CHECK(!ipc_recv(&op, buf, sizeof(buf)));

   /* One that does not fit is not sent cut short; the next one is. */
   {
      static char details[20000];
      memset(details, 'x', sizeof(details) - 1);
      presence.details = details;
      Discord_UpdatePresence(&presence);
      ipc_pump();
      CHECK(!ipc_recv(&op, buf, sizeof(buf)));
      presence.details = "fits";
      Discord_UpdatePresence(&presence);
      ipc_pump();
      CHECK(ipc_recv(&op, buf, sizeof(buf)));
      CHECK(strstr(buf, "\"details\":\"fits\"") != NULL);
      CHECK(buf[strlen(buf) - 1] == '}');
   }

   /* A join request without a name is dropped, without taking a slot
    * from the next one. */
   CHECK(ipc_send(DISCORD_OP_FRAME, "{\"cmd\":\"DISPATCH\",\"data\":"
            "{\"user\":{\"id\":\"111\"}},\"evt\":\"ACTIVITY_JOIN_REQUEST\"}"));
   CHECK(ipc_send(DISCORD_OP_FRAME, "{\"cmd\":\"DISPATCH\",\"data\":"
            "{\"user\":{\"id\":\"222\",\"username\":\"bob\"}},"
            "\"evt\":\"ACTIVITY_JOIN_REQUEST\"}"));
   CHECK(ipc_send(DISCORD_OP_FRAME, "{\"cmd\":\"DISPATCH\",\"data\":"
            "{\"secret\":\"s3cret\"},\"evt\":\"ACTIVITY_JOIN\"}"));
   CHECK(ipc_send(DISCORD_OP_FRAME, "{\"cmd\":\"SET_ACTIVITY\",\"data\":"
            "{\"code\":4000,\"message\":\"bad\"},\"evt\":\"ERROR\","
            "\"nonce\":\"3\"}"));
   ipc_pump();
   CHECK(join_requests == 1);
   CHECK(!strcmp(join_request_id, "222"));
   CHECK(!strcmp(join_request_name, "bob"));
   CHECK(!strcmp(join_secret, "s3cret"));
   CHECK(error_code == 4000);
   CHECK(!strcmp(error_text, "bad"));

   /* A ping is answered with its own payload */
   CHECK(ipc_send(DISCORD_OP_PING, "{\"p\":7}"));
   ipc_pump();
   CHECK(ipc_recv(&op, buf, sizeof(buf)));
   CHECK(op == DISCORD_OP_PONG);
   CHECK(!strcmp(buf, "{\"p\":7}"));

   /* Discord quitting is noticed, and a restarted one reconnected */
   close(ipc_peer);
   ipc_peer = -1;
   ipc_pump();
   CHECK(!discord_rpc_is_open(discord_rpc_inst));
   ipc_pump();
   ipc_peer = accept(ipc_server, NULL, NULL);
   CHECK(ipc_peer >= 0);
   if (ipc_peer >= 0)
   {
      CHECK(ipc_recv(&op, buf, sizeof(buf)));
      CHECK(op == DISCORD_OP_HANDSHAKE);
   }
   CHECK(ipc_send(DISCORD_OP_FRAME, "{\"cmd\":\"DISPATCH\",\"data\":"
            "{\"user\":{\"id\":\"42\",\"username\":\"alice\"}},"
            "\"evt\":\"READY\"}"));
   ipc_pump();
   CHECK(ready_calls == 2);
   CHECK(discord_rpc_is_open(discord_rpc_inst));
   /* It is told the presence again */
   ipc_pump();
   while (ipc_recv(&op, buf, sizeof(buf)))
      if (strstr(buf, "\"details\":\"fits\""))
         resent++;
   CHECK(resent == 1);

   /* A frame that arrives over several polls is gathered, not lost */
   {
      static const char body[] = "{\"cmd\":\"DISPATCH\",\"data\":"
            "{\"secret\":\"split\"},\"evt\":\"ACTIVITY_JOIN\"}";
      struct discord_frame_header hdr;
      hdr.opcode = DISCORD_OP_FRAME;
      hdr.length = (uint32_t)(sizeof(body) - 1);
      join_secret[0] = '\0';
      CHECK(write(ipc_peer, &hdr, 5) == 5);
      ipc_pump();
      CHECK(write(ipc_peer, (char*)&hdr + 5, sizeof(hdr) - 5)
            == (ssize_t)(sizeof(hdr) - 5));
      CHECK(write(ipc_peer, body, 20) == 20);
      ipc_pump();
      CHECK(!*join_secret);
      CHECK(discord_rpc_is_open(discord_rpc_inst));
      CHECK(write(ipc_peer, body + 20, sizeof(body) - 1 - 20)
            == (ssize_t)(sizeof(body) - 1 - 20));
      ipc_pump();
      CHECK(!strcmp(join_secret, "split"));
      CHECK(discord_rpc_is_open(discord_rpc_inst));
   }


   ipc_teardown();
}
#endif

int main(void)
{
   test_catalog();
   test_native_assets();
   test_urls();
#ifndef _WIN32
   test_ipc();
#endif
   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   printf("discord_rpc_test: OK\n");
   return 0;
}
