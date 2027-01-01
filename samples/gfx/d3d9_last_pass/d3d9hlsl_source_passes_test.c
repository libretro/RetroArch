/* gfx/drivers/d3d9hlsl.c's passes over a Cg shader's source other than
 * d3d9_hlsl_fixup_cg_source(): includes and conditionals, parameters, struct
 * semantics, struct samplers, vertex outputs and macro runs. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include "../../../gfx/video_shader_parse.h"

/* The driver reads its includes from the table below */
static RFILE  *test_open(const char *path, unsigned mode, unsigned hints);
static int64_t test_size(RFILE *fp);
static int64_t test_read(RFILE *fp, void *s, int64_t len);
static int     test_close(RFILE *fp);
static size_t  test_basedir(char *s);
static size_t  test_join(char *s, const char *dir, const char *path, size_t len);
static const char *test_parsed(void *files, const char *path, size_t *len);
#define video_shader_files_text test_parsed
#define filestream_open     test_open
#define filestream_get_size test_size
#define filestream_read     test_read
#define filestream_close    test_close
#define path_basedir        test_basedir
#define fill_pathname_join  test_join

#include "../../../gfx/drivers/d3d9hlsl.c"

static const struct
{
   const char *path;
   const char *text;
} files[] = {
   { "dir/a.inc",        "A\n#include \"sub/b.inc\"\n#include \"c.inc\"\n" },
   { "dir/sub/b.inc",    "B\n#include \"c.inc\"" },
   { "dir/sub/c.inc",    "sub C" },
   { "dir/c.inc",        "C\n" },
   { "dir/self.inc",     "x\n#include \"self.inc\"\n" },
   { "dir/comments.cg",  "a // { \\\nstill \\\r\nthis one\nb /* {\n\"\n */ c\n"
                         "#define D 1 /* two\nlines */ + 2 \\\n + 3 /* x\ny */\n"
                         "/* one\ntwo */ d\n#pragma parameter P \"a // b\" 1.0\n"
                         "e /**/ f / g /* open" },
   { "dir/slash.cg",     "\n/" }
};

static unsigned failures;
static unsigned opened;

static RFILE *test_open(const char *path, unsigned mode, unsigned hints)
{
   size_t i;
   (void)mode;
   (void)hints;
   for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
      if (!strcmp(files[i].path, path))
      {
         opened++;
         return (RFILE*)&files[i];
      }
   return NULL;
}

/* What the preset's parse has read, which there is no file of */
static const char *test_parsed(void *files, const char *path, size_t *len)
{
   static const char text[] = "P /* a\ncomment */ Q";
   (void)files;
   if (strcmp(path, "dir/parsed.inc"))
      return NULL;
   *len = sizeof(text) - 1;
   return text;
}

static const char *test_text(RFILE *fp)
{
   return files[((const char*)fp - (const char*)files) / sizeof(files[0])].text;
}

static int64_t test_size(RFILE *fp) { return (int64_t)strlen(test_text(fp)); }

static int64_t test_read(RFILE *fp, void *s, int64_t len)
{
   memcpy(s, test_text(fp), (size_t)len);
   return len;
}

static int test_close(RFILE *fp)
{
   (void)fp;
   return 0;
}

static size_t test_basedir(char *s)
{
   char *slash = strrchr(s, '/');
   if (slash)
      slash[1] = '\0';
   return strlen(s);
}

static size_t test_join(char *s, const char *dir, const char *path, size_t len)
{
   return (size_t)snprintf(s, len, "%s%s", dir, path);
}

/* Not reached: no preset is loaded here */
bool video_shader_load_preset_beside(const char *path,
      struct video_shader *shader, const struct video_shader *beside,
      void **files)
{
   (void)beside;
   (void)files;
   (void)path;
   (void)shader;
   return false;
}

/* Takes @got. NULL is a pass's way to say there was nothing to change. */
static void check(const char *name, char *got, const char *want)
{
   if ((!got != !want) || (got && strcmp(got, want)))
   {
      printf("FAIL %s\n  got  %.300s\n  want %.300s\n", name,
            got ? got : "(null)", want ? want : "(null)");
      failures++;
   }
   else
      printf("ok   %s\n", name);
   fflush(stdout);
   free(got);
}

/* What the includes come from, for the whole run: each is opened once */
static d3d9_hlsl_sources_t sources;

static char *expand(preproc_defines_t *defines, const char *source)
{
   d3d9_hlsl_text_t text = {0};
   if (!d3d9_hlsl_preprocess_includes(defines, &sources, &text, source,
            "dir/", 0))
      exit(2);
   return text.s;
}

static char *includes(const char *source)
{
   preproc_defines_t defines = {0};
   char *out = expand(&defines, source);
   preproc_defines_free(&defines);
   return out;
}

static void check_read_once(void)
{
   const char *a  = d3d9_hlsl_source_get(&sources, "dir/a.inc");
   unsigned before = opened;
   check("a file is read once and lent after that",
         includes("#include \"a.inc\"\n#include \"a.inc\"\n"),
         "A\nB\nsub C\nC\nA\nB\nsub C\nC\n");
   if (     !a || opened != before
         || d3d9_hlsl_source_get(&sources, "dir/a.inc") != a
         || d3d9_hlsl_source_get(&sources, "dir/none.inc"))
   {
      printf("FAIL opened %u more\n", opened - before);
      failures++;
   }
}

/* Passes compile side by side: one's names are not another's */
static void check_defines_apart(void)
{
   preproc_defines_t a = {0};
   preproc_defines_t b = {0};
   char *first  = expand(&a, "#define X 1\n");
   char *second = expand(&b,
         "#ifdef X\nx\n#else\ny\n#endif\n");
   bool apart   = first && second && strchr(second, 'y') && !strchr(second, 'x')
      && preproc_is_defined(&a, "X", 1) && !preproc_is_defined(&b, "X", 1);
   printf("%s two files' names kept apart\n", apart ? "ok  " : "FAIL");
   if (!apart)
      failures++;
   free(first);
   free(second);
   preproc_defines_free(&a);
   preproc_defines_free(&b);
}

static void check_parsed(void)
{
   unsigned before = opened;
   check("what the parse read is not opened",
         includes("#include \"parsed.inc\"\n#include \"parsed.inc\"\n"),
         "P  \n Q\nP  \n Q\n");
   if (opened != before)
   {
      printf("FAIL: %u opens of what the parse read\n", opened - before);
      failures++;
   }
}

static void check_includes(void)
{
   unsigned i;
   size_t n = 0;
   char source[8192];
   char want[8192];

   check("includes are found beside the file that names them",
         includes("#include \"a.inc\"\nend\n"),
         "A\nB\nsub C\nC\nend\n");
   check("a missing include leaves its line",
         includes("#include \"none.inc\"\n"), "#include \"none.inc\"\n");

   /* Sixteen levels are read, and what is below them is empty */
   for (i = 0; i < 16; i++)
      n += sprintf(want + n, "x\n");
   check("a file that includes itself ends",
         includes("#include \"self.inc\"\n"), want);

   /* More names than the 64 there was room for */
   for (n = 0, i = 0; i < 200; i++)
      n += sprintf(source + n, "#define NAME%03u 1\n", i);
   strcpy(want, source);
   strcpy(source + n, "#ifdef NAME199\nyes\n#else\nno\n#endif\n");
   strcpy(want + n, "yes\n");
   check("the 200th name is known", includes(source), want);
   check("names do not outlive their file",
         includes("#ifdef NAME001\nyes\n#else\nno\n#endif\n"), "no\n");
}

static char *parameters(const char *source)
{
   return d3d9_hlsl_parameters_to_uniforms(strdup(source));
}

static void check_parameters(void)
{
   char name[128];
   char value[600];
   char source[2048];
   char want[2048];

   check("a parameter",
         parameters("#pragma parameter A \"a\" 1.0 0.0 2.0 0.1\n#define A 1.0 // one\nx\n"),
         "#pragma parameter A \"a\" 1.0 0.0 2.0 0.1\nuniform float A = 1.0;\nx\n");
   check("a parameter commented out",
         parameters("//#pragma parameter A \"a\" 1.0\n#define A 1.0\n"),
         "//#pragma parameter A \"a\" 1.0\n#define A 1.0\n");

   memset(name, 'n', sizeof(name));
   name[127]  = '\0';
   memset(value, '1', sizeof(value));
   value[599] = '\0';
   sprintf(source, "#pragma parameter %s \"\" 1\n#define %s\t%s\nx\n", name, name, value);
   sprintf(want, "#pragma parameter %s \"\" 1\nuniform float %s = %s;\nx\n", name, name, value);
   check("a long name and a long value", parameters(source), want);
}

static void check_semantics(void)
{
   check("struct semantics",
         d3d9_hlsl_add_struct_semantics("struct S { float2 a; float2 b : TEXCOORD5; };\n"),
         "struct S { float2 a : TEXCOORD6; float2 b : TEXCOORD5; };\n");
   check("a struct without a name keeps its keyword",
         d3d9_hlsl_add_struct_semantics("struct { float x; } v;\nstruct S { float2 a; };\n"),
         "struct { float x; } v;\nstruct S { float2 a : TEXCOORD2; };\n");
}

static void check_samplers(void)
{
   check("struct samplers",
         d3d9_hlsl_decompose_struct_samplers(
            "struct orig {\nfloat2 s;\nuniform sampler2D _texture;\n};\n"
            "uniform orig ORIG;\ntex2D(ORIG._texture, c);\n"),
         "struct orig {\nfloat2 s;\n};\nuniform orig ORIG;\nsampler2D ORIG__texture;\n"
         "tex2D(ORIG__texture, c);\n");
   check("two declarations on a line, the last at the end of the source",
         d3d9_hlsl_decompose_struct_samplers(
            "struct o {\nsampler2D _texture;\n};\no A;o B;"),
         "struct o {\n};\no A;\nsampler2D A__texture;o B;\nsampler2D B__texture;");
}

static void check_outputs(void)
{
   unsigned i;
   size_t s = 0, w = 0;
   char *source = (char*)malloc(32 * 1024);
   char *want   = (char*)malloc(32 * 1024);
   if (!source || !want)
      exit(2);

   check("vertex outputs",
         d3d9_hlsl_init_vs_output_members("struct V { float4 p : POSITION; float2 t : T0; };\n"
            "V main_vertex() { V OUT; OUT.p = 1; return OUT; }\n"),
         "struct V { float4 p : POSITION; float2 t : T0; };\n"
         "V main_vertex() { V OUT; OUT.p = 1; OUT.t = 0;\nreturn OUT; }\n");
   check("vertex outputs all written",
         d3d9_hlsl_init_vs_output_members("struct V { float4 p; };\n"
            "V main_vertex() { V OUT; OUT.p = 1; return OUT; }\n"), NULL);

   /* Thirty of 200 characters, past the 2048 there was room for */
   s  = sprintf(source, "struct V { ");
   for (i = 0; i < 30; i++)
      s += sprintf(source + s, "float m%0199u; ", i);
   s += sprintf(source + s, "};\nV main_vertex() { V OUT; ");
   memcpy(want, source, s);
   w  = s;
   for (i = 0; i < 30; i++)
      w += sprintf(want + w, "OUT.m%0199u = 0;\n", i);
   strcpy(source + s, "return OUT; }\n");
   strcpy(want + w, "return OUT; }\n");
   check("vertex outputs of thousands of characters",
         d3d9_hlsl_init_vs_output_members(source), want);
   free(source);
   free(want);
}

static void check_loops(void)
{
   check("a macro run",
         d3d9_hlsl_convert_macro_loops(
            "#define L(i) x += i;\\\n y;\nL(0) L(1)\nL(2) L(3) L(4)\nend\n"),
         "/* #define L(i) x += i;\\\n y; */\n"
         "[loop] for (int i = 0; i <= 4; i++) {\nx += i; y;\n}\n\nend\n");
   check("a run too short",
         d3d9_hlsl_convert_macro_loops("#define L(i) x += i;\nL(0) L(1) L(2)\n"), NULL);
   check("a run ahead of its macro",
         d3d9_hlsl_convert_macro_loops("L(0) L(1) L(2) L(3) L(4)\n#define L(i) x += i;\n"),
         NULL);
}

int main(void)
{
   d3d9_hlsl_sources_init(&sources, NULL);
   check("comments",
         d3d9_hlsl_read_file("dir/comments.cg"),
         "a \nb  \n\n c\n#define D 1   + 2 \\\n + 3  \n \n d\n"
         "#pragma parameter P \"a // b\" 1.0\ne   f / g  ");
   check("no comment", d3d9_hlsl_read_file("dir/slash.cg"), "\n/");
   check_defines_apart();
   check_includes();
   check_read_once();
   check_parsed();
   check_parameters();
   check_semantics();
   check_samplers();
   check_outputs();
   check_loops();
   d3d9_hlsl_sources_free(&sources);
   puts(failures ? "source passes: failures" : "source passes: pass");
   return failures ? 1 : 0;
}
