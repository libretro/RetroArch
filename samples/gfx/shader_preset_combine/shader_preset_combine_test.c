/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (shader_preset_combine_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Prepend/append of a preset, through the real preset parser with
 * gfx/video_shader_parse.c compiled into this unit so the static
 * combine step is reachable. The second preset is appended to the
 * first in place:
 *
 *  - its first pass stops taking the simulated SourceSize;
 *  - LUTs keep their filter, wrap and mipmap settings, and a LUT id
 *    the first preset already has keeps the first preset's entry;
 *  - the parameter list merged from the two resolved lists matches a
 *    fresh resolve of every pass source, with the second preset's
 *    values winning;
 *  - passes past the limit are dropped with the parameters they own,
 *    and the HDR mode follows the second preset only when all of its
 *    passes fit. */

#include "../../../gfx/video_shader_parse.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static char fixture[PATH_MAX_LENGTH];

#define CHECK(cond, what) do { if (!(cond)) { \
   fprintf(stderr, "[FAIL] %s (line %d)\n", what, __LINE__); \
   failures++; } } while (0)

static void write_file(const char *name, const char *contents,
      char *s, size_t len)
{
   FILE *f;
   fill_pathname_join(s, fixture, name, len);
   if (!(f = fopen(s, "wb")))
   {
      fprintf(stderr, "cannot write %s\n", s);
      exit(1);
   }
   fputs(contents, f);
   fclose(f);
}

static struct video_shader *load(const char *path)
{
   struct video_shader *shader = (struct video_shader*)
      calloc(1, sizeof(*shader));
   if (!shader || !video_shader_load_preset_into_shader(path, shader))
   {
      fprintf(stderr, "cannot load %s\n", path);
      exit(1);
   }
   return shader;
}

static const struct video_shader_parameter *find_param(
      const struct video_shader *s, const char *id)
{
   unsigned i;
   for (i = 0; i < s->num_parameters; i++)
      if (string_is_equal(s->parameters[i].id, id))
         return &s->parameters[i];
   return NULL;
}

static const struct video_shader_lut *find_lut(
      const struct video_shader *s, const char *id)
{
   unsigned i;
   for (i = 0; i < s->luts; i++)
      if (string_is_equal(s->lut[i].id, id))
         return &s->lut[i];
   return NULL;
}

/* What the combine produced, against a resolve of every pass source
 * with the two presets' values laid over it, first then second. */
static void check_matches_resolve(const struct video_shader *combined,
      const struct video_shader *first, const struct video_shader *second)
{
   unsigned i;
   struct video_shader *ref = (struct video_shader*)
      calloc(1, sizeof(*ref));

   ref->passes = combined->passes;
   for (i = 0; i < combined->passes; i++)
      ref->pass[i] = combined->pass[i];
   video_shader_resolve_parameters(ref);

   /* The slang resolver keeps the first declaration of an id; the plain
    * reader this unit builds keeps repeats, so they are dropped here. */
   {
      unsigned j, n = 0;
      for (i = 0; i < ref->num_parameters; i++)
      {
         for (j = 0; j < n; j++)
            if (string_is_equal(ref->parameters[j].id, ref->parameters[i].id))
               break;
         if (j < n)
            continue;
         if (n != i)
         {
            struct video_shader_parameter *d = &ref->parameters[n];
            struct video_shader_parameter *c = &ref->parameters[i];
            d->pass    = c->pass;
            d->minimum = c->minimum;
            d->initial = c->initial;
            d->maximum = c->maximum;
            d->step    = c->step;
            strlcpy(d->id,   c->id,   sizeof(d->id));
            strlcpy(d->desc, c->desc, sizeof(d->desc));
            video_shader_param_set(d, video_shader_param_get(c));
         }
         n++;
      }
      ref->num_parameters = n;
   }

   for (i = 0; i < ref->num_parameters; i++)
   {
      const struct video_shader_parameter *p;
      if ((p = find_param(first, ref->parameters[i].id)))
         video_shader_param_set(&ref->parameters[i],
               video_shader_param_get(p));
      if ((p = find_param(second, ref->parameters[i].id)))
         video_shader_param_set(&ref->parameters[i],
               video_shader_param_get(p));
   }

   CHECK(ref->num_parameters == combined->num_parameters,
         "the merged list has as many parameters as a fresh resolve");
   for (i = 0; i < ref->num_parameters && i < combined->num_parameters; i++)
   {
      const struct video_shader_parameter *a = &ref->parameters[i];
      const struct video_shader_parameter *b = &combined->parameters[i];
      CHECK(string_is_equal(a->id, b->id),
            "the merged list is in resolve order");
      CHECK(a->pass == b->pass, "a merged parameter keeps its owning pass");
      CHECK(video_shader_param_get(a) == video_shader_param_get(b),
            "a merged parameter has the value a resolve gives it");
      CHECK(a->initial == b->initial && a->minimum == b->minimum
            && a->maximum == b->maximum && a->step == b->step,
            "a merged parameter keeps its declared range");
   }
   free(ref);
}

static void check_append(const char *first_path, const char *second_path)
{
   const struct video_shader_lut *lut;
   const struct video_shader_parameter *p;
   struct video_shader *a      = load(first_path);
   struct video_shader *b      = load(second_path);
   struct video_shader *a_orig = load(first_path);

   video_shader_append_shader(a, b);

   CHECK(a->passes == 4, "the combined preset has four passes");
   CHECK( a->pass[0].use_simulated_res,
         "the first preset's first pass keeps the simulated size");
   CHECK(!a->pass[2].use_simulated_res,
         "the second preset's first pass no longer reads the core frame");
   CHECK(a->hdr_mode == b->hdr_mode,
         "the HDR mode follows the second preset when all of it fits");

   CHECK(a->luts == 2, "the duplicate LUT id is kept once");
   lut = find_lut(a, "lutA");
   CHECK(lut && strstr(lut->path, "a.png"),
         "a LUT id both presets have keeps the first preset's entry");
   CHECK(lut && lut->filter == RARCH_FILTER_LINEAR
         && lut->wrap == RARCH_WRAP_REPEAT && lut->mipmap,
         "the first preset's LUT keeps its filter, wrap and mipmap");
   lut = find_lut(a, "lutB");
   CHECK(lut && lut->filter == RARCH_FILTER_NEAREST
         && lut->wrap == RARCH_WRAP_MIRRORED_REPEAT && lut->mipmap,
         "an appended LUT keeps its filter, wrap and mipmap");

   p = find_param(a, "S");
   CHECK(p && video_shader_param_get(p) == 0.75f,
         "a parameter both presets set takes the second preset's value");
   p = find_param(a, "A");
   CHECK(p && video_shader_param_get(p) == 2.0f,
         "a parameter only the first preset sets keeps its value");
   p = find_param(a, "C");
   CHECK(p && p->pass == 3,
         "an appended parameter is owned by its pass in the combined chain");

   check_matches_resolve(a, a_orig, b);
   free(a_orig);
   free(b);
   free(a);
}

static void check_limit(const char *first_path, const char *second_path)
{
   unsigned i;
   struct video_shader *a = load(first_path);
   struct video_shader *b = load(second_path);
   struct video_shader *a_orig;

   /* Fill the first preset to one pass short of the limit. */
   for (i = a->passes; i < GFX_MAX_SHADERS - 1; i++)
   {
      a->pass[i] = a->pass[1];
      a->pass[i].use_simulated_res = false;
   }
   a->passes = GFX_MAX_SHADERS - 1;
   a_orig    = (struct video_shader*)malloc(sizeof(*a_orig));
   memcpy(a_orig, a, sizeof(*a));

   video_shader_append_shader(a, b);

   CHECK(a->passes == GFX_MAX_SHADERS, "the combined chain stops at the limit");
   CHECK(a->hdr_mode == 0,
         "the HDR mode is cleared when the second preset is cut short");
   CHECK(find_param(a, "B") != NULL,
         "a parameter owned by a kept pass is merged");
   CHECK(find_param(a, "C") == NULL,
         "a parameter owned by a dropped pass is left out with it");

   check_matches_resolve(a, a_orig, b);
   free(a_orig);
   free(b);
   free(a);
}

static struct video_shader *resave(const struct video_shader *s,
      bool reference, bool *is_ref)
{
   char path[PATH_MAX_LENGTH];
   char *text = NULL;
   int64_t len = 0;
   fill_pathname_join(path, fixture, "saved.slangp", sizeof(path));
   CHECK(video_shader_write_preset(path, s, reference), "the preset is saved");
   if (filestream_read_file(path, (void**)&text, &len) && text)
      *is_ref = strstr(text, "#reference") != NULL;
   free(text);
   return load(path);
}

static void check_same(const struct video_shader *a,
      const struct video_shader *b, const char *what)
{
   unsigned i;
   CHECK(a->passes == b->passes, what);
   CHECK(a->hdr_mode == b->hdr_mode && a->feedback_pass == b->feedback_pass, what);
   for (i = 0; i < a->passes && i < b->passes; i++)
   {
      const struct video_shader_pass *p = &a->pass[i];
      const struct video_shader_pass *q = &b->pass[i];
      CHECK(string_is_equal(p->source.path, q->source.path), what);
      CHECK(string_is_equal(p->alias, q->alias), what);
      CHECK(p->filter == q->filter && p->wrap == q->wrap
            && p->mipmap == q->mipmap
            && p->frame_count_mod == q->frame_count_mod
            && p->use_simulated_res == q->use_simulated_res, what);
      CHECK(p->fbo.flags == q->fbo.flags
            && p->fbo.type_x == q->fbo.type_x && p->fbo.type_y == q->fbo.type_y
            && p->fbo.scale_x == q->fbo.scale_x && p->fbo.scale_y == q->fbo.scale_y
            && p->fbo.abs_x == q->fbo.abs_x && p->fbo.abs_y == q->fbo.abs_y, what);
   }
   CHECK(a->luts == b->luts, what);
   for (i = 0; i < a->luts && i < b->luts; i++)
      CHECK(string_is_equal(a->lut[i].id, b->lut[i].id)
            && string_is_equal(a->lut[i].path, b->lut[i].path)
            && a->lut[i].filter == b->lut[i].filter
            && a->lut[i].wrap == b->lut[i].wrap
            && a->lut[i].mipmap == b->lut[i].mipmap, what);
   CHECK(a->num_parameters == b->num_parameters, what);
   for (i = 0; i < a->num_parameters && i < b->num_parameters; i++)
      CHECK(string_is_equal(a->parameters[i].id, b->parameters[i].id)
            && video_shader_param_get(&a->parameters[i])
                  == video_shader_param_get(&b->parameters[i]), what);
}

/* Change everything, save, load, compare; as a full preset and as one
 * that refers to the preset it was made from */
static void check_round_trip(const char *preset)
{
   unsigned ref, i;
   for (ref = 0; ref < 2; ref++)
   {
      bool is_ref            = false;
      struct video_shader *s = load(preset);
      struct video_shader *t = resave(s, ref != 0, &is_ref);
      CHECK(is_ref == (ref != 0), "an unchanged preset is saved as asked");
      check_same(s, t, "an unchanged preset");
      free(t);

      video_shader_param_set(&s->parameters[0], 3.0f);
      s->hdr_mode = 0;
      strlcpy(s->lut[1].path, s->lut[0].path, sizeof(s->lut[1].path));
      t = resave(s, ref != 0, &is_ref);
      CHECK(is_ref == (ref != 0), "values and textures do not need a full preset");
      check_same(s, t, "values, HDR mode and a texture");
      free(t);

      for (i = 0; i < s->passes; i++)
      {
         struct video_shader_pass *p = &s->pass[i];
         p->filter            = i ? RARCH_FILTER_LINEAR : RARCH_FILTER_NEAREST;
         p->wrap              = i ? RARCH_WRAP_REPEAT : RARCH_WRAP_MIRRORED_REPEAT;
         p->mipmap            = i == 0;
         p->frame_count_mod   = 60 + i;
         p->use_simulated_res = i != 0;
         p->fbo.flags         = FBO_SCALE_FLAG_VALID
            | (i ? FBO_SCALE_FLAG_FP_FBO : FBO_SCALE_FLAG_SRGB_FBO);
         p->fbo.type_x        = i ? RARCH_SCALE_ABSOLUTE : RARCH_SCALE_VIEWPORT;
         p->fbo.type_y        = i ? RARCH_SCALE_ORIGINAL : RARCH_SCALE_INPUT;
         p->fbo.scale_x       = i ? 1.0f : 1.5f;
         p->fbo.scale_y       = 2.25f;
         p->fbo.abs_x         = i ? 640 : 0;
         snprintf(p->alias, sizeof(p->alias), "Alias%u", i);
      }
      s->feedback_pass = 1;
      t = resave(s, ref != 0, &is_ref);
      CHECK(!is_ref, "changed passes need a full preset");
      check_same(s, t, "every value of a pass");
      free(t);
      free(s);

      /* a pass less: the one that is left keeps its values */
      s = load(preset);
      video_shader_param_set(&s->parameters[0], 3.0f);
      s->passes--;
      video_shader_resolve_parameters(s);
      CHECK(video_shader_param_get(&s->parameters[0]) == 3.0f,
            "a pass less keeps the values of the others");
      t = resave(s, ref != 0, &is_ref);
      CHECK(!is_ref, "a pass less needs a full preset");
      check_same(s, t, "a pass less");
      free(t);
      free(s);
   }
}

/* As many textures as there can be, with long names */
static void check_many_textures(const char *preset)
{
   unsigned i;
   bool is_ref;
   struct video_shader *s = load(preset);
   struct video_shader *t;
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
   {
      s->lut[i] = s->lut[0];
      snprintf(s->lut[i].id, sizeof(s->lut[i].id),
            "%02u_a_name_that_takes_all_of_the_room_there_is_for_a_name_of_it", i);
   }
   s->luts = GFX_MAX_TEXTURES;
   t       = resave(s, false, &is_ref);
   check_same(s, t, "as many textures as there can be");
   free(t);
   free(s);
}

#ifdef __linux__
/* inotify delivers writes synchronously. Reopen the watch for each file
 * so a pending event from an earlier edit cannot satisfy the check. */
static void check_reference_watch(void)
{
   static const char *const names[] = {
      "outer.slangp", "middle.slangp", "first.slangp", "pa.slang", "pa2.slang"
   };
   char path[PATH_MAX_LENGTH], outer[PATH_MAX_LENGTH];
   size_t i;
   if (!file_watch_supported())
      return;
   write_file("middle.slangp", "#reference \"first.slangp\"\n", path, sizeof(path));
   write_file("outer.slangp", "#reference \"middle.slangp\"\n", outer, sizeof(outer));
   config_get_ptr()->bools.video_shader_watch_files = true;
   for (i = 0; i < ARRAY_SIZE(names); i++)
   {
      struct video_shader *shader = load(outer);
      FILE *file;
      free(shader);
      fill_pathname_join(path, fixture, names[i], sizeof(path));
      if ((file = fopen(path, "ab")))
      {
         fputc('\n', file);
         fclose(file);
         CHECK(video_shader_check_for_changes(), names[i]);
      }
      else
         CHECK(false, names[i]);
   }
   config_get_ptr()->bools.video_shader_watch_files = false;
   file_watch_free(file_change_data);
   file_change_data = NULL;
}
#endif

int main(int argc, char **argv)
{
   char first[PATH_MAX_LENGTH];
   char second[PATH_MAX_LENGTH];
   char tmp[PATH_MAX_LENGTH];

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s <scratch-dir>\n", argv[0]);
      return 2;
   }
   strlcpy(fixture, argv[1], sizeof(fixture));

   write_file("pa.slang",
         "#version 450\n"
         "#pragma parameter A \"A\" 1.0 0.0 4.0 1.0\n"
         "#pragma parameter S \"S\" 0.5 0.0 1.0 0.25\n", tmp, sizeof(tmp));
   write_file("pa2.slang", "#version 450\n", tmp, sizeof(tmp));
   write_file("pb.slang",
         "#version 450\n"
         "#pragma parameter B \"B\" 1.0 0.0 4.0 1.0\n"
         "#pragma parameter S \"S\" 0.5 0.0 1.0 0.25\n", tmp, sizeof(tmp));
   write_file("pc.slang",
         "#version 450\n"
         "#pragma parameter C \"C\" 0.0 0.0 1.0 1.0\n", tmp, sizeof(tmp));
   write_file("a.png", "", tmp, sizeof(tmp));
   write_file("a2.png", "", tmp, sizeof(tmp));
   write_file("b.png", "", tmp, sizeof(tmp));

   write_file("first.slangp",
         "shaders = \"2\"\n"
         "shader0 = \"pa.slang\"\n"
         "shader1 = \"pa2.slang\"\n"
         "textures = \"lutA\"\n"
         "lutA = \"a.png\"\n"
         "lutA_linear = \"true\"\n"
         "lutA_wrap_mode = \"repeat\"\n"
         "lutA_mipmap = \"true\"\n"
         "parameters = \"A;S\"\n"
         "A = \"2.0\"\n"
         "S = \"0.25\"\n", first, sizeof(first));
   write_file("second.slangp",
         "shaders = \"2\"\n"
         "shader0 = \"pb.slang\"\n"
         "shader1 = \"pc.slang\"\n"
         "hdr_mode = \"1\"\n"
         "textures = \"lutA;lutB\"\n"
         "lutA = \"a2.png\"\n"
         "lutB = \"b.png\"\n"
         "lutB_linear = \"false\"\n"
         "lutB_wrap_mode = \"mirrored_repeat\"\n"
         "lutB_mipmap = \"true\"\n"
         "parameters = \"S;B\"\n"
         "S = \"0.75\"\n"
         "B = \"3.0\"\n", second, sizeof(second));

   check_append(first, second);
   check_limit(first, second);
   check_round_trip(second);
   check_many_textures(first);
#ifdef __linux__
   check_reference_watch();
#endif

   if (failures)
   {
      fprintf(stderr, "%d check(s) failed\n", failures);
      return 1;
   }
   printf("[pass] shader_preset_combine_test\n");
   return 0;
}
