/* gfx/drivers/d3d9hlsl.c's rewrite of a Cg shader into HLSL: what it makes
 * of the vertex and fragment input macros and of struct constructors, at
 * the lengths shaders usually have and at ones past any fixed buffer. */

#include "../../../gfx/drivers/d3d9hlsl.c"

static unsigned failures;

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

static void check(const char *name, const char *source, const char *want)
{
   char *got = d3d9_hlsl_fixup_cg_source(source);
   if (!got || strcmp(got, want))
   {
      printf("FAIL %s\n  got  %.200s\n  want %.200s\n", name,
            got ? got : "(null)", want);
      failures++;
   }
   else
      printf("ok   %s\n", name);
   free(got);
}

/* A macro with @count uniforms and as many parameters with semantics */
static void check_long_macro(unsigned count)
{
   unsigned i;
   size_t cap   = (size_t)count * 64 + 64;
   char *source = (char*)malloc(cap);
   char *want   = (char*)malloc(cap);
   size_t s = 0, w = 0;
   if (!source || !want)
      exit(2);
   s += sprintf(source + s, "#define COMPAT_IN_VERTEX ");
   for (i = 0; i < count; i++)
   {
      s += sprintf(source + s, "%suniform float4 u%05u, float4 a%05u : T%u",
            i ? ", " : "", i, i, i);
      w += sprintf(want + w, "uniform float4 u%05u;\n", i);
   }
   s += sprintf(source + s, "\n");
   w += sprintf(want + w, "#define COMPAT_IN_VERTEX ");
   for (i = 0; i < count; i++)
      w += sprintf(want + w, "%sfloat4 a%05u : T%u", i ? ", " : "", i, i);
   w += sprintf(want + w, "\n");
   check(count > 100 ? "a macro of thousands of characters" : "a macro",
         source, want);
   free(source);
   free(want);
}

/* A struct constructor with @len characters of arguments */
static void check_constructor(unsigned len)
{
   static const char head[] = "struct S { float a; };\nvoid f() { S v; v = S(";
   char *args   = (char*)malloc(len + 1);
   char *source = (char*)malloc(len + 256);
   char *want   = (char*)malloc(len + 256);
   if (!args || !source || !want)
      exit(2);
   memset(args, '1', len);
   args[len] = '\0';
   sprintf(source, "%s%s); }\n", head, args);
   sprintf(want, "struct S { float a : TEXCOORD0; };\nvoid f() { S v; "
         "{ S _sc = {%s}; v = _sc; } }\n", args);
   /* The members' semantics are another pass's: as they come in */
   memmove(strstr(want, " : TEXCOORD0"), strstr(want, " : TEXCOORD0") + 12,
         strlen(strstr(want, " : TEXCOORD0") + 12) + 1);
   check(len > 1000 ? "a constructor of thousands of characters"
         : "a constructor", source, want);
   free(args);
   free(source);
   free(want);
}

int main(void)
{
   check("a vertex macro",
         "#define COMPAT_IN_VERTEX float4 p : POSITION, uniform float4x4 m, in_vertex VIN, OTHER\n",
         "uniform float4x4 m;\nstatic in_vertex VIN;\n"
         "#define COMPAT_IN_VERTEX float4 p : POSITION, OTHER\n");
   check("a fragment macro",
         "#define COMPAT_IN_FRAGMENT uniform sampler2D s, out_vertex VOUT\n",
         "uniform sampler2D s;\n#define COMPAT_IN_FRAGMENT out_vertex VOUT\n");
   check("globals declared once",
         "#define COMPAT_IN_VERTEX uniform float a, uniform float b\n"
         "#define COMPAT_IN_FRAGMENT uniform float a, uniform float c\n",
         "uniform float a;\nuniform float b;\n#define COMPAT_IN_VERTEX \n"
         "uniform float c;\n#define COMPAT_IN_FRAGMENT \n");
   check("static for a constant, not for a parameter",
         "const float k = 2.0;\nfloat f(const float x,\n const float2 y,"
         " float z = 1.0) { return x; }\n",
         "static const float k = 2.0;\nfloat f(const float x,\n const float2 y,"
         " float z = 1.0) { return x; }\n");
   check("whole words only",
         "#define t(x) texture(x, texture2, mytexture)\n"
         "texture2 mytexture texture; mod remod mod1 fract vec3 xvec3 mixer mix\n",
         "#define t(x) _texture(x, texture2, mytexture)\n"
         "texture2 mytexture _texture; fmod remod mod1 frac float3 xvec3 mixer lerp\n");
   check_long_macro(3);
   check_long_macro(2000);
   check_constructor(8);
   check_constructor(20000);
   puts(failures ? "cg fixup: failures" : "cg fixup: pass");
   return failures ? 1 : 0;
}
