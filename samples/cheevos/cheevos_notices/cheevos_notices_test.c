/* What cheevos/cheevos.c puts on screen for leaderboards and for a game
 * mastered, with titles as short as usual and longer than its buffers:
 * they are the server's. Run under ASan, a write past one fails. */

#include "../../../cheevos/cheevos.c"

static unsigned failures;
static char notice[1024];
static settings_t settings;
static int hardcore;

settings_t *config_get_ptr(void) { return &settings; }

int rc_client_get_hardcore_enabled(const rc_client_t *client)
{
   (void)client;
   return hardcore;
}

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MSG_LEADERBOARD_STARTED:    return "Started";
      case MSG_LEADERBOARD_FAILED:     return "Failed";
      case MSG_LEADERBOARD_SUBMISSION: return "Submitted %s for %s";
      case MSG_LEADERBOARD_RANK:       return "Rank: %d";
      case MSG_LEADERBOARD_BEST:       return "Best: %s";
      case MSG_CHEEVOS_MASTERED_GAME:  return "Mastered %s";
      case MSG_CHEEVOS_COMPLETED_GAME: return "Completed %s";
      default:                         break;
   }
   return "";
}

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
   strlcpy(notice, msg, sizeof(notice));
}

static void check(const char *name, const char *want)
{
   if (strcmp(notice, want))
   {
      printf("FAIL %s\n  got  \"%s\"\n  want \"%s\"\n", name, notice, want);
      failures++;
   }
   else
      printf("ok   %s\n", name);
   notice[0] = '\0';
}

int main(void)
{
   size_t len;
   rc_client_leaderboard_t lboard;
   rc_client_leaderboard_scoreboard_t score;
   char title[401];
   char want[1024];

   memset(&lboard, 0, sizeof(lboard));
   memset(&score, 0, sizeof(score));
   settings.bools.cheevos_visibility_lboard_start  = true;
   settings.bools.cheevos_visibility_lboard_submit = true;
   settings.bools.cheevos_visibility_lboard_cancel = true;
   settings.bools.cheevos_visibility_mastery       = true;
   strlcpy(score.submitted_score, "100", sizeof(score.submitted_score));
   strlcpy(score.best_score, "200", sizeof(score.best_score));
   score.new_rank     = 7;

   lboard.title       = "Board";
   lboard.description = "Be quick";
   rcheevos_lboard_started(&lboard);
   check("started", "Started: Board- Be quick");
   rcheevos_lboard_canceled(&lboard);
   check("canceled", "Failed: Board");
   rcheevos_lboard_submitted(&lboard, &score);
   check("submitted, not the best", "Submitted 100 for Board (Best: 200)");
   strlcpy(score.best_score, "100", sizeof(score.best_score));
   rcheevos_lboard_submitted(&lboard, &score);
   check("submitted, the best", "Submitted 100 for Board (Rank: 7)");

   rcheevos_show_completion_placard("Game", "1");
   check("completed", "Completed Game");
   hardcore = 1;
   rcheevos_show_completion_placard("Game", "1");
   check("mastered", "Mastered Game");

   /* Every length around the buffers' 256, and well past */
   for (len = 200; len < sizeof(title); len++)
   {
      memset(title, 't', len);
      title[len]   = '\0';
      lboard.title = title;

      snprintf(want, 256, "Started: %s- Be quick", title);
      rcheevos_lboard_started(&lboard);
      if (strcmp(notice, want))
         check("started, a long title", want);
      rcheevos_lboard_canceled(&lboard);
      snprintf(want, 256, "Failed: %s", title);
      if (strcmp(notice, want))
         check("canceled, a long title", want);
      rcheevos_lboard_submitted(&lboard, &score);
      snprintf(want, 256, "Submitted 100 for %s", title);
      if (strncmp(notice, want, strlen(want)))
         check("submitted, a long title", want);
   }

   puts(failures ? "notices: failures" : "notices: pass");
   return failures ? 1 : 0;
}
