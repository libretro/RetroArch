/* The bundled getopt_long: "--" ends the options, and what follows it
 * is left in its order, even an operand that looks like an option. */
#include <stdio.h>
#include <string.h>

#include <compat/getopt.h>

static unsigned failures;

#define CHECK(cond, what) \
   do { if (!(cond)) { failures++; \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, what); } } while (0)

static const struct option opts[] = {
   { "session", 0, NULL, 's' },
   { "config",  1, NULL, 'c' },
   { NULL,      0, NULL, 0 }
};

/* Parses @argv and writes the options seen, then the operands left,
 * separated by '|', into @out. */
static void parse(int argc, char **argv, char *out, size_t len)
{
   int c, i;
   size_t n = 0;
   optind   = 0;
   out[0]   = '\0';
   while ((c = getopt_long(argc, argv, "vc:", opts, NULL)) != -1)
   {
      if (n + 2 >= len)
         break;
      out[n++] = (char)c;
      if (c == 'c' && optarg)
      {
         size_t l = strlen(optarg);
         if (n + l + 3 >= len)
            break;
         out[n++] = '=';
         memcpy(out + n, optarg, l);
         n += l;
         out[n++] = ',';
      }
      out[n] = '\0';
   }
   for (i = optind; i < argc; i++)
   {
      size_t l = strlen(argv[i]);
      if (n + l + 2 >= len)
         break;
      out[n++] = '|';
      memcpy(out + n, argv[i], l);
      n += l;
      out[n] = '\0';
   }
}

int main(void)
{
   char out[256];
   {
      char *argv[] = { "ra", "-v", "--session", "-c", "cfg", "--",
         "a.bin", "-b.bin", "--c.bin", NULL };
      parse(9, argv, out, sizeof(out));
      CHECK(!strcmp(out, "vsc=cfg,|a.bin|-b.bin|--c.bin"),
            "operands after -- were parsed or reordered");
   }
   {
      char *argv[] = { "ra", "x", "-v", "--", "y", NULL };
      parse(5, argv, out, sizeof(out));
      CHECK(!strcmp(out, "v|x|y"),
            "an operand before -- did not stay ahead of those after it");
   }
   {
      char *argv[] = { "ra", "a", "-v", "b", "--config=k", NULL };
      parse(5, argv, out, sizeof(out));
      CHECK(!strcmp(out, "vc=k,|a|b"),
            "options among operands without -- changed");
   }
   {
      char *argv[] = { "ra", "--", NULL };
      parse(2, argv, out, sizeof(out));
      CHECK(!strcmp(out, "") && optind == 2, "a lone -- was not stepped over");
   }
   {
      char *argv[] = { "ra", "-c", "--", "rom", NULL };
      parse(4, argv, out, sizeof(out));
      CHECK(!strcmp(out, "c=--,|rom"), "-- as an option's argument ended the options");
   }
   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   fprintf(stderr, "[pass] getopt_long option terminator\n");
   return 0;
}
