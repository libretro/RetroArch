/* The view, projection and translation matrices of gfx/math/matrix_4x4.h
 * and vec3_normalize(), checked by where they send known points. All of
 * them have to work with matrix_4x4_multiply() and column vectors. */

#include <stdio.h>
#include <math.h>

#include <gfx/math/vector_3.h>
#include <gfx/math/matrix_4x4.h>

static int fails;

static void check(const char *what, int ok)
{
   printf("  %-60s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      fails++;
}

/* The point (x, y, z, 1) through mat, after the divide by w. */
static int sends(math_matrix_4x4 mat, float x, float y, float z,
      float to_x, float to_y, float to_z)
{
   int i;
   float in[4];
   float to[3];
   float out[4];

   in[0] = x;
   in[1] = y;
   in[2] = z;
   in[3] = 1.0f;
   to[0] = to_x;
   to[1] = to_y;
   to[2] = to_z;

   for (i = 0; i < 4; i++)
      out[i] = MAT_ELEM_4X4(mat, i, 0) * in[0]
             + MAT_ELEM_4X4(mat, i, 1) * in[1]
             + MAT_ELEM_4X4(mat, i, 2) * in[2]
             + MAT_ELEM_4X4(mat, i, 3) * in[3];

   for (i = 0; i < 3; i++)
      if (!(fabs(out[i] / out[3] - to[i]) < 0.0001))
         return 0;
   return 1;
}

int main(void)
{
   math_matrix_4x4 view, proj, move, both;
   vec3_t v, eye, center, up;
   float half_fov = 3.14159265f / 4.0f;

   v[0] = 2.0f;
   v[1] = 3.0f;
   v[2] = 6.0f;
   vec3_normalize(v);
   check("vec3_normalize keeps the direction",
            fabs(v[0] - 2.0f / 7.0f) < 0.0001
         && fabs(v[1] - 3.0f / 7.0f) < 0.0001
         && fabs(v[2] - 6.0f / 7.0f) < 0.0001);

   matrix_4x4_translate(move, 10.0f, 20.0f, 30.0f);
   check("translate moves a point", sends(move, 1.0f, 2.0f, 3.0f,
            11.0f, 22.0f, 33.0f));

   /* From (4, 2, 5) towards (1, 2, 1): five units away. */
   eye[0]    = 4.0f;
   eye[1]    = 2.0f;
   eye[2]    = 5.0f;
   center[0] = 1.0f;
   center[1] = 2.0f;
   center[2] = 1.0f;
   up[0]     = 0.0f;
   up[1]     = 1.0f;
   up[2]     = 0.0f;
   matrix_4x4_lookat(view, eye, center, up);
   check("lookat puts the eye at the origin",
         sends(view, 4.0f, 2.0f, 5.0f, 0.0f, 0.0f, 0.0f));
   check("lookat puts the center straight ahead",
         sends(view, 1.0f, 2.0f, 1.0f, 0.0f, 0.0f, -5.0f));
   check("lookat keeps up pointing up",
         sends(view, 4.0f, 3.0f, 5.0f, 0.0f, 1.0f, 0.0f));
   check("lookat has right on the right",
         sends(view, 4.8f, 2.0f, 4.4f, 1.0f, 0.0f, 0.0f));

   matrix_4x4_projection(proj, 2.0f * half_fov, 2.0f, 1.0f, 100.0f);
   check("projection sends the near plane to -1",
         sends(proj, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, -1.0f));
   check("projection sends the far plane to 1",
         sends(proj, 0.0f, 0.0f, -100.0f, 0.0f, 0.0f, 1.0f));
   check("projection sends the near corner to the corner",
         sends(proj, 2.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f));

   /* The near plane, one unit ahead of the eye. */
   matrix_4x4_multiply(both, proj, view);
   check("projection times view",
         sends(both, 3.4f, 2.0f, 4.2f, 0.0f, 0.0f, -1.0f));

   /* The same with the eye and center moved to their places. */
   matrix_4x4_translate(move, 4.0f, 2.0f, 5.0f);
   matrix_4x4_multiply(both, view, move);
   check("view times translate",
         sends(both, -3.0f, 0.0f, -4.0f, 0.0f, 0.0f, -5.0f));

   printf("%s\n", fails ? "FAIL" : "ALL OK");
   return fails ? 1 : 0;
}
