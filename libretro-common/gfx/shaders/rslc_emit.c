/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rslc_emit.c).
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

/* rslc TU 3: GLSL / GLSL ES / HLSL / MSL printers.
 *
 * One structured walker over the IR with a skin per language.  A
 * Vulkan-only build leaves this unit out and defines RSLC_NO_TEXT, and
 * rslc_ir.c refuses the textual destinations itself.
 *
 * The GLSL skin prints what the SPIR-V emitter encodes: constant
 * expressions appear already folded (the GL compiler must not fold
 * them again in its own precision), only functions main reaches are
 * printed, and the interface is named as the caller asks through
 * opts->names so a driver can bind by name.  Push constants have no
 * GLSL form; the push block becomes a struct type and one uniform
 * of it, and members are reached through that instance.
 *
 * The HLSL skin (opts->version is the shader model, 40 or 50) lays
 * the stage out as the D3D filter chains bind it: the uniform block
 * as cbuffer b0 and the push block as cbuffer b1, each member at its
 * block offset, Texture2D + SamplerState pairs at the binding, the
 * inputs and outputs as statics behind a wrapper main whose structs
 * carry TEXCOORDn / SV_Target / SV_Position semantics.  Matrices are
 * spelled transposed, so a row_major cbuffer member overlays its
 * std140 bytes and a product prints as mul() with swapped operands.
 * Aggregate constructors, which HLSL has no expression for, become
 * initialiser lists in declarations and temporaries elsewhere.
 *
 * The MSL skin lays the stage out as the Metal filter chain binds it:
 * the uniform block at buffer 0 and the push block at buffer 1 as
 * structs at their block offsets (vec3 packed where its tail is
 * taken, padding where Metal would pack tighter), textures and
 * samplers at the binding, attributes, varyings and colour outputs in
 * the stage_in / return structs.  Metal has no globals: every
 * function takes what it reaches - interface variables and globals
 * by reference, blocks as constant references, samplers as texture +
 * sampler pairs - and main0 holds them.  Arrays are metal::array. */

#include <stdio.h>   /* sprintf: a float far from 1 and a version number */
#include <string.h>

#include "rslc_share.h"

struct rslc_pr
{
   struct rslc_ctx         *c;
   struct rslc_pbuf         out;
   const struct rslc_names *names;
   uint8_t                 *reach;
   uint8_t                 *used;          /* variables reachable code names */
   uint8_t                 *lifted;        /* HLSL: local constant aggregates moved to file scope */
   /* MSL has no globals: fenv[f * envn + v] says function f reaches
    * interface variable, global or sampler v, or (v = nvars + k) block
    * k, which it then takes as a parameter */
   uint8_t                 *fenv;
   uint32_t                 envn;
   /* MSL: C++ scoping.  A variable named like a function is suffixed
    * (symfn, by symbol index); an environment parameter shadowed by a
    * local of the function being printed is suffixed too (renamed) */
   uint8_t                 *symfn;
   uint8_t                 *renamed;
   /* MSL: printing a program-scope constant's initialiser, where a
    * constant it names prints as its value (Metal builds no global
    * constructors to copy one constant into another) */
   bool                     msl_ginit;
#ifdef RSLC_EXTENDED
   bool                     msl_boolread;   /* inside the bool(...) of a block read */
   bool                     msl_dual;       /* a dual-source output: every color names its index */
   const struct rslc_var   *fb_out;         /* GLSL: the output an input attachment reads */
#endif
   uint8_t                 *active[RSLC_MAX_BLOCKS];
   unsigned                 version;
   unsigned                 indent;
   unsigned                 sampler_prec_done;
   /* HLSL: aggregate constructors have no expression form, so each
    * one in a statement is hoisted into a temporary declared before
    * it; the table maps those nodes to their temporaries */
   uint32_t                *hoist;
   uint32_t                 nhoist;
   uint32_t                 hoist_cap;
   uint32_t                 ntemps;
   /* MSL: vector components passed to out parameters go through a
    * temporary written back after the statement (node, temp pairs) */
   uint32_t                 wb[16];
   uint32_t                 nwb;
   uint32_t                 hl_uses;        /* RSLC_HL_* helpers the code needs */
   unsigned                 loops;          /* loops around what prints */
   bool                     in_main;
   bool                     es;
   bool                     cafe;        /* GLSL for CafeGLSL, see rslc.h */
   bool                     hlsl;
   bool                     msl;
   bool                     ok;
   bool                     uses_packing;   /* a pack or unpack builtin in reachable code */
   bool                     uses_gather;    /* textureGather in reachable code */
   bool                     uses_bitcast;   /* floatBitsToInt and kin in reachable code */
   bool                     uses_gather_comp; /* ... with a component other than 0 */
   bool                     uses_gpu5;      /* the integer builtins of GLSL 4.00 */
   bool                     uses_derivctl;  /* the Fine and Coarse derivatives */
   bool                     uses_levels;    /* textureQueryLevels */
   bool                     uses_lod;       /* textureQueryLod */
   /* GLSL before 4.30 and ES before 3.10 have no arrays of arrays: one
    * prints as a single array, a[i][j] as a[i * N + j].  What has no
    * such form keeps them all, behind GL_ARB_arrays_of_arrays. */
   bool                     flat_arrays;
   uint32_t                 es_helpers;     /* PR_ES_*: builtins of ES 3.10 written out */
};

/* MSL functions but main0: under fast math a call rounds apart from inlined code */
#define RSLC_MSL_FN "static inline __attribute__((always_inline)) "

/* HLSL helper functions, printed once when used. */
#define RSLC_HL_MOD           (1u << 0)
#define RSLC_HL_SIZE_F        (1u << 1)
#define RSLC_HL_SIZE_I        (1u << 2)
#define RSLC_HL_SIZE_U        (1u << 3)
#define RSLC_HL_INV2          (1u << 4)
#define RSLC_HL_INV3          (1u << 5)
#define RSLC_HL_INV4          (1u << 6)
#define RSLC_HL_PACK_UNORM2   (1u << 7)
#define RSLC_HL_UNPACK_UNORM2 (1u << 8)
#define RSLC_HL_PACK_SNORM2   (1u << 9)
#define RSLC_HL_UNPACK_SNORM2 (1u << 10)
#define RSLC_HL_PACK_UNORM4   (1u << 11)
#define RSLC_HL_UNPACK_UNORM4 (1u << 12)
#define RSLC_HL_PACK_SNORM4   (1u << 13)
#define RSLC_HL_UNPACK_SNORM4 (1u << 14)
#define RSLC_HL_PACK_HALF     (1u << 15)
#define RSLC_HL_UNPACK_HALF   (1u << 16)
#define RSLC_HL_BFE_I         (1u << 17)
#define RSLC_HL_BFE_U         (1u << 18)
#define RSLC_HL_BFI           (1u << 19)
#define RSLC_HL_LEVELS        (1u << 20)
#define RSLC_HL_CMUL2         (1u << 21)
#define RSLC_HL_CMUL3         (1u << 22)
#define RSLC_HL_CMUL4         (1u << 23)
#define RSLC_HL_FINDLSB       (1u << 24)
#define RSLC_HL_FINDMSB_I     (1u << 25)
#define RSLC_HL_FINDMSB_U     (1u << 26)
#define RSLC_HL_SIZE_X        (1u << 27)   /* RSLC_EXTENDED samplers */
#define RSLC_HL_GATHER        (1u << 28)   /* shader model 4.0 has none */
#define RSLC_HL_SELECT        (1u << 29)   /* ?: of a struct */
#define RSLC_HL_LOOP          (1u << 30)   /* a loop: see pr_hl_implicit */

/* ---- output ---- */

static void pr_s(struct rslc_pr *p, const char *s)
{
   size_t n = strlen(s);
   if (!p->ok)
      return;
   if (n > p->out.cap - p->out.len && !rslc_pbuf_reserve(p->c, &p->out, n))
   {
      p->ok = false;
      return;
   }
   memcpy(p->out.data + p->out.len, s, n);
   p->out.len += n;
}

static void pr_c(struct rslc_pr *p, char ch)
{
   if (!p->ok)
      return;
   if (p->out.len == p->out.cap && !rslc_pbuf_reserve(p->c, &p->out, 1))
   {
      p->ok = false;
      return;
   }
   p->out.data[p->out.len++] = (uint8_t)ch;
}

static void pr_u(struct rslc_pr *p, uint32_t v)
{
   if (p->ok && !rslc_pbuf_putu(p->c, &p->out, v))
      p->ok = false;
}

static void pr_nl(struct rslc_pr *p)
{
   size_t spaces = (size_t)p->indent * 3;
   if (!p->ok)
      return;
   if (!rslc_pbuf_reserve(p->c, &p->out, 1 + spaces))
   {
      p->ok = false;
      return;
   }
   p->out.data[p->out.len++] = '\n';
   if (spaces)
   {
      memset(p->out.data + p->out.len, ' ', spaces);
      p->out.len += spaces;
   }
}

/* A finite float that is not negative as "%.9g" has it in the C locale,
 * in buf (24 bytes); its length.  From 1e-4 to 1e9 the nine digits are
 * the float times a power of ten, which 64 bits hold exactly: what is
 * rounded is the float itself, halves to even. */
static size_t pr_float_digits(char *buf, float f)
{
   static const uint32_t pow10[10] = {
      1u, 10u, 100u, 1000u, 10000u, 100000u, 1000000u, 10000000u,
      100000000u, 1000000000u
   };
   char     digits[10];
   uint32_t bits, whole;
   uint64_t q = 0;
   unsigned i, n, places = 0;
   size_t   at = 0;

   memcpy(&bits, &f, sizeof(bits));
   if (f >= 1e-4f && f < 1e9f)
   {
      const uint32_t m = (bits & 0x7fffffu) | 0x800000u;
      const int      e = (int)(bits >> 23) - 150;   /* f is m * 2^e */
      if (e >= 0)
         q = (uint64_t)m << e;
      else
      {
         const unsigned s = (unsigned)-e;
         uint64_t       scaled = 0, rest, half;
         /* as many places as make nine digits of it */
         for (places = f < 1.0f ? 9 : 0; places <= 12; places++)
         {
            scaled = (uint64_t)m * pow10[places < 9 ? places : 9];
            if (places > 9)
               scaled *= pow10[places - 9];
            if ((scaled >> s) >= pow10[8])
               break;
         }
         if (places <= 12)
         {
            q    = scaled >> s;
            half = (uint64_t)1 << (s - 1);
            rest = scaled & ((half << 1) - 1);
            if (rest > half || (rest == half && (q & 1)))
               q++;
         }
      }
      while (places && q && q % 10 == 0)
      {
         q /= 10;
         places--;
      }
   }
   if (!q && f != 0.0f)
   {
      /* and whatever the locale has for the point */
      const size_t len = (size_t)sprintf(buf, "%.9g", (double)f);
      for (i = 0; i < len; i++)
      {
         if ((buf[i] >= '0' && buf[i] <= '9') || buf[i] == 'e'
               || buf[i] == '+' || buf[i] == '-')
            buf[at++] = buf[i];
         else if (!at || buf[at - 1] != '.')
            buf[at++] = '.';
      }
      return at;
   }

   whole = (uint32_t)q;
   n     = 0;
   do
   {
      digits[n++] = (char)('0' + whole % 10);
      whole      /= 10;
   } while (whole);
   if (places >= n)
   {
      buf[at++] = '0';
      buf[at++] = '.';
      for (i = n; i < places; i++)
         buf[at++] = '0';
   }
   while (n)
   {
      buf[at++] = digits[--n];
      if (n && n == places)
         buf[at++] = '.';
   }
   return at;
}

/* A float as a literal that reads back to the same float: nine
 * significant digits, always with a point or an exponent. */
static void pr_float(struct rslc_pr *p, float f)
{
   char buf[48];
   size_t i, n;
   uint32_t bits;
   bool has_point = false;
   if (f != f)
   {
      pr_s(p, p->hlsl ? "asfloat(0x7fc00000u)" : p->msl ? "as_type<float>(0x7fc00000u)" : "(0.0 / 0.0)");
      return;
   }
   memcpy(&bits, &f, sizeof(bits));
   if ((bits & 0x7fffffffu) == 0x7f800000u)
   {
      if (p->hlsl)
         pr_s(p, f < 0 ? "asfloat(0xff800000u)" : "asfloat(0x7f800000u)");
      else if (p->msl)
         pr_s(p, f < 0 ? "as_type<float>(0xff800000u)" : "as_type<float>(0x7f800000u)");
      else
         pr_s(p, f < 0 ? "(-1.0 / 0.0)" : "(1.0 / 0.0)");
      return;
   }
   n = 0;
   if (bits >> 31)   /* -0.0 too */
   {
      buf[n++] = '-';
      f        = -f;
   }
   n += pr_float_digits(buf + n, f);
   for (i = 0; i < n; i++)
      if (buf[i] == '.' || buf[i] == 'e')
         has_point = true;
   if (!has_point)
   {
      buf[n++] = '.';
      buf[n++] = '0';
   }
   if (p->hlsl || p->msl)
      buf[n++] = 'f';
   buf[n] = '\0';
   pr_s(p, buf);
}

static void pr_int(struct rslc_pr *p, int32_t v)
{
   char buf[24];
   if (v == (-2147483647 - 1))
      strcpy(buf, p->hlsl ? "int(0x80000000u)" : "(-2147483647 - 1)");
   else
      sprintf(buf, "%d", (int)v);
   pr_s(p, buf);
}

/* ---- types ---- */

static void pr_type(struct rslc_pr *p, const struct rslc_type *t);
static void pr_ident(struct rslc_pr *p, const struct rslc_sym *name);

static void pr_scalar_prefix(struct rslc_pr *p, unsigned base)
{
   switch (base)
   {
      case RSLC_BASE_BOOL: pr_c(p, 'b'); break;
      case RSLC_BASE_INT:  pr_c(p, 'i'); break;
      case RSLC_BASE_UINT: pr_c(p, 'u'); break;
      default: break;
   }
}

static void pr_scalar_name(struct rslc_pr *p, unsigned base)
{
   switch (base)
   {
      case RSLC_BASE_BOOL: pr_s(p, "bool"); break;
      case RSLC_BASE_INT:  pr_s(p, "int"); break;
      case RSLC_BASE_UINT: pr_s(p, "uint"); break;
      default:             pr_s(p, "float"); break;
   }
}

/* HLSL: a GLSL matrix of C columns is printed as floatCxR, whose rows
 * are the GLSL columns, so M[i] and every constructor keep their
 * meaning and the memory layout of a row_major cbuffer member is the
 * std140 one; products swap their operands in mul() (see pr_expr). */
#ifdef RSLC_EXTENDED
/* MSL: a storage image's access, from its type. */
static const char *pr_msl_image_access(const struct rslc_type *t)
{
   return t->rows == RSLC_IMG_WRITEONLY ? "write"
      : t->rows == RSLC_IMG_READONLY ? "read" : "read_write";
}
#endif

static void pr_type(struct rslc_pr *p, const struct rslc_type *t)
{
   switch (t->kind)
   {
      case RSLC_TY_VOID:
         pr_s(p, "void");
         break;
      case RSLC_TY_SCALAR:
         pr_scalar_name(p, t->base);
         break;
      case RSLC_TY_VEC:
         if (p->hlsl || p->msl)
         {
            pr_scalar_name(p, t->base);
            pr_u(p, t->rows);
            break;
         }
         pr_scalar_prefix(p, t->base);
         pr_s(p, "vec");
         pr_u(p, t->rows);
         break;
      case RSLC_TY_MAT:
         if (p->hlsl || p->msl)
         {
            pr_s(p, "float");
            pr_u(p, t->cols);
            pr_c(p, 'x');
            pr_u(p, t->rows);
            break;
         }
         pr_s(p, "mat");
         pr_u(p, t->cols);
         if (t->rows != t->cols)
         {
            pr_c(p, 'x');
            pr_u(p, t->rows);
         }
         break;
      case RSLC_TY_SAMPLER2D:
         if (p->hlsl)
         {
            pr_s(p, "Texture2D<");
            pr_scalar_name(p, t->base);
            pr_s(p, "4>");
            break;
         }
         if (p->msl)
         {
            pr_s(p, "texture2d<");
            pr_scalar_name(p, t->base);
            pr_c(p, '>');
            break;
         }
         pr_scalar_prefix(p, t->base);
         pr_s(p, "sampler2D");
         break;
#ifdef RSLC_EXTENDED
      case RSLC_TY_SAMPLER2DARRAY:
      case RSLC_TY_SAMPLER2DMSARRAY:
      case RSLC_TY_SAMPLERBUFFER:
         if (p->msl)
         {
            pr_s(p, t->kind == RSLC_TY_SAMPLER2DARRAY ? "texture2d_array<"
                  : t->kind == RSLC_TY_SAMPLER2DMSARRAY ? "texture2d_ms_array<" : "texture_buffer<");
            pr_scalar_name(p, t->base);
            pr_c(p, '>');
            break;
         }
         if (p->hlsl)
         {
            pr_s(p, t->kind == RSLC_TY_SAMPLER2DARRAY ? "Texture2DArray<"
                  : t->kind == RSLC_TY_SAMPLER2DMSARRAY ? "Texture2DMSArray<" : "Buffer<");
            pr_scalar_name(p, t->base);
            pr_s(p, "4>");
            break;
         }
         pr_scalar_prefix(p, t->base);
         pr_s(p, t->kind == RSLC_TY_SAMPLER2DARRAY ? "sampler2DArray"
               : t->kind == RSLC_TY_SAMPLER2DMSARRAY ? "sampler2DMSArray" : "samplerBuffer");
         break;
      case RSLC_TY_SUBPASSINPUT:
         /* MSL alone prints one: the attachment's value, read as a
          * fragment input */
         pr_s(p, "float4");
         break;
      case RSLC_TY_IMAGE2D:
      case RSLC_TY_IMAGE2DARRAY:
         if (p->hlsl)
         {
            /* four-component formats only; rgba8 reads and writes as unorm */
            pr_s(p, t->kind == RSLC_TY_IMAGE2D ? "RWTexture2D<" : "RWTexture2DArray<");
            if (t->cols == RSLC_IMGFMT_RGBA8)
               pr_s(p, "unorm ");
            pr_scalar_name(p, t->base);
            pr_s(p, "4>");
            break;
         }
         if (p->msl)
         {
            pr_s(p, t->kind == RSLC_TY_IMAGE2D ? "texture2d<" : "texture2d_array<");
            pr_scalar_name(p, t->base);
            pr_s(p, ", access::");
            pr_s(p, pr_msl_image_access(t));
            pr_c(p, '>');
            break;
         }
         pr_scalar_prefix(p, t->base);
         pr_s(p, t->kind == RSLC_TY_IMAGE2D ? "image2D" : "image2DArray");
         break;
#endif
      case RSLC_TY_STRUCT:
         if (t->name)
            pr_ident(p, t->name);
         else
            pr_s(p, "anon");
         break;
      case RSLC_TY_ARRAY:
         if (p->msl)
         {
            /* metal::array copies and returns, which a C array cannot */
            pr_s(p, "array<");
            pr_type(p, t->elem);
            pr_s(p, ", ");
            pr_u(p, t->array_len);
            pr_c(p, '>');
            break;
         }
         pr_type(p, t->elem);
         break;
   }
}

/* An array whose elements are arrays. */
#define PR_IS_NESTED(t) ((t)->kind == RSLC_TY_ARRAY && (t)->elem->kind == RSLC_TY_ARRAY)

/* GLSL ES 3.00 lacks these: functions of the stage's own do them */
#define PR_ES_PACK_UNORM4   (1u << 0)
#define PR_ES_UNPACK_UNORM4 (1u << 1)
#define PR_ES_PACK_SNORM4   (1u << 2)
#define PR_ES_UNPACK_SNORM4 (1u << 3)
#define PR_ES_BITCOUNT      (1u << 4)
#define PR_ES_FINDLSB       (1u << 5)
#define PR_ES_GATHER        (1u << 6)   /* and one bit up each for int and uint */
#define PR_ES_IGATHER       (1u << 7)
#define PR_ES_UGATHER       (1u << 8)

static uint32_t pr_es_helper(const struct rslc_pr *p, const struct rslc_node *n)
{
   if (!p->es || p->version >= 310)
      return 0;
   switch (n->a)
   {
      case RSLC_BFN_PACKUNORM4X8:   return PR_ES_PACK_UNORM4;
      case RSLC_BFN_UNPACKUNORM4X8: return PR_ES_UNPACK_UNORM4;
      case RSLC_BFN_PACKSNORM4X8:   return PR_ES_PACK_SNORM4;
      case RSLC_BFN_UNPACKSNORM4X8: return PR_ES_UNPACK_SNORM4;
      case RSLC_BFN_BITCOUNT:       return PR_ES_BITCOUNT;
      case RSLC_BFN_FINDLSB:        return PR_ES_FINDLSB | PR_ES_BITCOUNT;
      case RSLC_BFN_TEXTUREGATHER:
      case RSLC_BFN_TEXTUREGATHEROFFSET:
         return n->type->base == RSLC_BASE_INT ? PR_ES_IGATHER
            : n->type->base == RSLC_BASE_UINT ? PR_ES_UGATHER : PR_ES_GATHER;
      default:                      return 0;
   }
}

/* The array suffix of a declarator: name[N][M]. */
static void pr_array_suffix(struct rslc_pr *p, const struct rslc_type *t)
{
   if (p->msl)
      return;   /* the type carries it */
   if (p->flat_arrays && PR_IS_NESTED(t))
   {
      uint32_t len = 1;
      for (; t->kind == RSLC_TY_ARRAY; t = t->elem)
         len *= t->array_len;
      pr_c(p, '[');
      pr_u(p, len);
      pr_c(p, ']');
      return;
   }
   while (t->kind == RSLC_TY_ARRAY)
   {
      pr_c(p, '[');
#ifdef RSLC_EXTENDED
      if (t->array_len)   /* a storage buffer's unsized last member */
#endif
      pr_u(p, t->array_len);
      pr_c(p, ']');
      t = t->elem;
   }
}

/* type[N] for constructor syntax */
static void pr_type_full(struct rslc_pr *p, const struct rslc_type *t)
{
   pr_type(p, t);
   pr_array_suffix(p, t);
}

/* GLSL ES: an opaque type takes its own precision, highp where none is
 * stated: sampler2D and samplerCube default to lowp, which is no format
 * for a float texture, and the others have no default at all.  Int and
 * uint sampler2D have the statements the stage opens with. */
static void pr_precision(struct rslc_pr *p, unsigned prec, const struct rslc_type *t)
{
   const struct rslc_type *bt = t;
   if (!p->es)
      return;
   while (bt->kind == RSLC_TY_ARRAY)
      bt = bt->elem;
   if (bt->kind == RSLC_TY_STRUCT || bt->kind == RSLC_TY_VOID || bt->base == RSLC_BASE_BOOL)
      return;
   if (!prec && (RSLC_TY_IS_SAMPLER(bt->kind) || RSLC_TY_IS_IMAGE(bt->kind)))
   {
      if (bt->kind == RSLC_TY_SAMPLER2D && bt->base != RSLC_BASE_FLOAT)
         return;
      prec = RSLC_PREC_HIGH;
   }
   switch (prec)
   {
      case RSLC_PREC_LOW:    pr_s(p, "lowp "); break;
      case RSLC_PREC_MEDIUM: pr_s(p, "mediump "); break;
      case RSLC_PREC_HIGH:   pr_s(p, "highp "); break;
      default: break;
   }
}

/* ---- names ---- */

static const char *pr_block_instance(struct rslc_pr *p, unsigned block)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   const char *forced = NULL;
   /* the frontend's names are for its two blocks; further ones keep
    * theirs. Without RSLC_EXTENDED every block is one of those two,
    * so the index test folds away. */
   if (p->names && (RSLC_MAX_BLOCKS == 2 || block < 2))
      forced = b->push ? p->names->push_instance : p->names->ubo_instance;
   if (forced)
      return forced;
   return b->instance ? b->instance->str : NULL;
}

/* Identifiers the shader may use that the printed language reserves
 * or that collide with a builtin function: GLSL ES forbids redefining
 * builtins, and a few words are keywords only outside Vulkan GLSL. */
static bool pr_name_reserved(struct rslc_pr *p, const struct rslc_sym *name)
{
   /* One space-separated list per identifier length. The symbol already
    * carries its length, so only words of that width need comparing. */
   static const char *const reserved[3][25] = {
      { /* GLSL */
         /*  0 */ NULL,
         /*  1 */ NULL,
         /*  2 */ NULL,
         /*  3 */ "asm",
         /*  4 */ "cast enum goto half long this",
         /*  5 */ "class dmat2 dmat3 dmat4 dvec2 dvec3 dvec4 fixed fvec2 fvec3 "
                  "fvec4 hvec2 hvec3 hvec4 input patch short union using",
         /*  6 */ "active buffer common double extern filter inline output packed "
                  "public sample shared sizeof static superp",
         /*  7 */ "image1D image2D precise texture typedef varying",
         /*  8 */ "coherent external noinline readonly resource restrict template "
                  "unsigned",
         /*  9 */ "attribute interface namespace partition row_major writeonly",
         /* 10 */ "subroutine",
         /* 11 */ "atomic_uint",
         /* 12 */ NULL,
         /* 13 */ "sampler3DRect",
      },
      { /* HLSL */
         /*  0 */ NULL,
         /*  1 */ NULL,
         /*  2 */ NULL,
         /*  3 */ "asm ddx ddy dst lit mad mul new rcp try",
         /*  4 */ "auto char clip enum fmod frac goto half int1 int2 int3 int4 "
                  "lerp line long pass this",
         /*  5 */ "abort asint atan2 bool1 bool2 bool3 bool4 class dword false "
                  "log10 msad4 noise point rsqrt short snorm tex1D tex2D tex3D "
                  "throw uint1 uint2 uint3 uint4 union unorm using",
         /*  6 */ "Buffer asuint delete double errorf export extern float1 float2 "
                  "float3 float4 friend inline linear matrix printf public sample "
                  "shared signed sincos sizeof static string vector",
         /*  7 */ "asfloat cbuffer compile fxgroup lineadj mutable precise "
                  "private sampler tbuffer texCUBE texture typedef uniform "
                  "virtual",
         /*  8 */ "asdouble centroid ddx_fine ddy_fine explicit f16tof32 f32tof16 "
                  "isfinite min12int min16int operator register saturate template "
                  "triangle typename unsigned volatile",
         /*  9 */ "Texture1D Texture2D Texture3D countbits interface min16uint "
                  "namespace protected row_major technique",
         /* 10 */ "const_cast ddx_coarse ddy_coarse min10float min16float "
                  "packoffset stateblock",
         /* 11 */ "TextureCube firstbitlow groupshared reversebits static_cast "
                  "triangleadj",
         /* 12 */ "SamplerState column_major dynamic_cast firstbithigh",
         /* 13 */ "noperspective pixelfragment",
         /* 14 */ "vertexfragment",
         /* 15 */ "nointerpolation",
         /* 16 */ "reinterpret_cast",
         /* 17 */ NULL,
         /* 18 */ NULL,
         /* 19 */ NULL,
         /* 20 */ NULL,
         /* 21 */ NULL,
         /* 22 */ "SamplerComparisonState",
      },
      { /* Metal */
         /*  0 */ NULL,
         /*  1 */ NULL,
         /*  2 */ "or",
         /*  3 */ "abs all and any asm clz cos ctz dot exp fma log max min mix "
                  "new not pow sin tan try vec xor",
         /*  4 */ "auto bias ceil char dfdx dfdy enum fmod goto half long modf "
                  "powr quad rint sign simd sqrt step this",
         /*  5 */ "array atan2 bitor catch clamp class compl cross decay floor "
                  "fract frexp half2 half3 half4 isinf isnan ldexp level main0 "
                  "metal or_eq round rsqrt short throw trunc uchar union using",
         /*  6 */ "and_eq bitand delete device export extern friend fwidth inline "
                  "kernel length not_eq public select signed size_t sizeof static "
                  "thread typeid ushort vertex xor_eq",
         /*  7 */ "alignas alignof as_type concept mutable nullptr private "
                  "reflect refract sampler texture typedef virtual wchar_t",
         /*  8 */ "char16_t char32_t constant decltype distance explicit fragment "
                  "noexcept operator popcount register requires saturate template "
                  "typename unsigned volatile",
         /*  9 */ "component constexpr namespace normalize protected ptrdiff_t "
                  "transpose",
         /* 10 */ "const_cast gradient2d smoothstep",
         /* 11 */ "determinant faceforward insert_bits static_cast threadgroup",
         /* 12 */ "dynamic_cast extract_bits reverse_bits thread_local",
         /* 13 */ "packed_float3 static_assert",
         /* 14 */ "simd_broadcast",
         /* 15 */ NULL,
         /* 16 */ "reinterpret_cast",
         /* 17 */ NULL,
         /* 18 */ NULL,
         /* 19 */ NULL,
         /* 20 */ NULL,
         /* 21 */ NULL,
         /* 22 */ "pack_float_to_unorm4x8 threadgroup_imageblock",
         /* 23 */ NULL,
         /* 24 */ "unpack_unorm4x8_to_float",
      },
   };
   const char *word;
   size_t len = name->len;
   if (name->bfn)
      return true;   /* a builtin function's name */
   if (len >= sizeof(reserved[0]) / sizeof(reserved[0][0]))
      return false;
   word = reserved[p->hlsl ? 1 : p->msl ? 2 : 0][len];
   if (!word)
      return false;
   for (;;)
   {
      if (*word == *name->str && !memcmp(word, name->str, len))
         return true;
      if (!word[len])
         break;
      word += len + 1;
   }
   return false;
}

/* Write the interned spelling without escaping reserved words. */
static void pr_sym(struct rslc_pr *p, const struct rslc_sym *name)
{
   if (p->ok && !rslc_pbuf_put(p->c, &p->out, name->str, name->len))
      p->ok = false;
}

static void pr_ident(struct rslc_pr *p, const struct rslc_sym *name)
{
   pr_sym(p, name);
   if (pr_name_reserved(p, name))
      pr_c(p, '_');
}

/* HLSL: a cbuffer has no instance, so a block's members are globals
 * named instance_member (bare for an unnamed block). */
static void pr_hlsl_member(struct rslc_pr *p, unsigned block, uint32_t member)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   if (b->instance)
   {
      /* the prefix keeps it clear of every reserved word */
      pr_sym(p, b->instance);
      pr_c(p, '_');
      pr_sym(p, b->type->fields[member].name);
      return;
   }
   pr_ident(p, b->type->fields[member].name);
}

/* MSL: the block instance a function or the entry point receives. */
static const char *pr_msl_instance(struct rslc_pr *p, unsigned block)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
#ifdef RSLC_EXTENDED
   static const char *const further[RSLC_MAX_BLOCKS] = {
      "_ubo", "_push", "_b2", "_b3", "_b4", "_b5", "_b6", "_b7", "_b8", "_b9" };
   if (!b->instance && block >= 2)
      return further[block];
#endif
   return b->instance ? b->instance->str : (b->push ? "_push" : "_ubo");
}

#ifdef RSLC_EXTENDED
/* MSL: a block's struct name, and the address space and reference a
 * function takes it by: constant for a uniform block, device for a
 * storage buffer, const device when it is read only. */
static void pr_msl_block_ref(struct rslc_pr *p, unsigned block)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   pr_s(p, !b->buffer ? "constant " : b->readonly ? "const device " : "device ");
   pr_s(p, b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO"));
   pr_s(p, "& ");
}

/* MSL: the Metal index of a block, sampler or image: the binding the
 * shader gave it. */
static uint32_t pr_msl_index(uint32_t binding)
{
   return binding == RSLC_UNSET ? 0 : binding;
}
#endif

/* Flattened blocks (rslc_names.flatten): the vec4 array's name. */
static const char *pr_flat_name(struct rslc_pr *p, unsigned block)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   const char *forced = b->push ? p->names->push_block : p->names->ubo_block;
   if (forced)
      return forced;
   return b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO");
}

/* The vec4 slots a flattened block takes; 0 when a member cannot be
 * read out of them. */
static uint32_t pr_flat_slots(struct rslc_pr *p, unsigned block)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   bool     std140 = !b->push || b->std140;
   uint32_t i, end = 0;
   for (i = 0; i < b->type->nfields; i++)
   {
      const struct rslc_type *t = b->type->fields[i].type;
      uint32_t a, sz, st, off = rslc_layout_field_offset(b->type, i, std140);
      rslc_layout_of_type(t, std140, &a, &sz, &st);
      (void)a;
      if (     (t->kind != RSLC_TY_SCALAR && t->kind != RSLC_TY_VEC
               && t->kind != RSLC_TY_MAT)
            || t->base == RSLC_BASE_BOOL
            || (t->kind == RSLC_TY_MAT && (st != 16 || (off & 15)))
            || (t->kind != RSLC_TY_MAT && (off & 15) + sz > 16))
         return 0;
      if (off + sz > end)
         end = off + sz;
   }
   return (end + 15) / 16;
}

/* Member @m of flattened block @block, read out of its vec4 array. */
static void pr_flat_member(struct rslc_pr *p, unsigned block, uint32_t m)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   const struct rslc_type      *t = b->type->fields[m].type;
   const char *name = pr_flat_name(p, block);
   uint32_t off  = rslc_layout_field_offset(b->type, m, !b->push || b->std140);
   uint32_t slot = off / 16, comp = (off & 15) / 4, i, c;
   if (t->kind == RSLC_TY_MAT)
   {
      pr_type(p, t);
      pr_c(p, '(');
      for (c = 0; c < t->cols; c++)
      {
         if (c)
            pr_s(p, ", ");
         pr_s(p, name);
         pr_c(p, '[');
         pr_u(p, slot + c);
         pr_c(p, ']');
         if (t->rows < 4)
         {
            pr_c(p, '.');
            for (i = 0; i < t->rows; i++)
               pr_c(p, "xyzw"[i]);
         }
      }
      pr_c(p, ')');
      return;
   }
   if (t->base == RSLC_BASE_INT)
      pr_s(p, "floatBitsToInt(");
   else if (t->base == RSLC_BASE_UINT)
      pr_s(p, "floatBitsToUint(");
   pr_s(p, name);
   pr_c(p, '[');
   pr_u(p, slot);
   pr_c(p, ']');
   if (comp || t->rows < 4)
   {
      pr_c(p, '.');
      for (i = 0; i < t->rows; i++)
         pr_c(p, "xyzw"[comp + i]);
   }
   if (t->base == RSLC_BASE_INT || t->base == RSLC_BASE_UINT)
      pr_c(p, ')');
}

/* Whether an expression reads another variable named like v.  In
 * GLSL a local's name comes into scope after its initializer, so
 * vec2 x = x; reads the outer x; in HLSL it would read itself. */
static bool pr_reads_namesake(struct rslc_pr *p, uint32_t node, const struct rslc_var *v)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node)
      return false;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
         return false;
      case RSLC_OP_VAR:
         return p->c->prog.vars[n->a] != v && p->c->prog.vars[n->a]->name == v->name;
      case RSLC_OP_MEMBER:
      case RSLC_OP_SWIZZLE:
      case RSLC_OP_CONVERT:
      case RSLC_OP_UNARY:
         return pr_reads_namesake(p, n->a, v);
      case RSLC_OP_CALL:
      case RSLC_OP_BUILTIN:
      case RSLC_OP_CONSTRUCT:
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            if (pr_reads_namesake(p, rslc_list_item(p->c, n->b, i), v))
               return true;
         return false;
      default:
         return pr_reads_namesake(p, n->a, v) || pr_reads_namesake(p, n->b, v)
            || pr_reads_namesake(p, n->c, v);
   }
}

static void pr_var_name(struct rslc_pr *p, const struct rslc_var *v)
{
   const struct rslc_names *nm = p->names;
   if (p->msl)
   {
      switch (v->storage)
      {
         case RSLC_ST_MEMBER:
            pr_s(p, pr_msl_instance(p, v->block));
            pr_c(p, '.');
            pr_ident(p, p->c->prog.blocks[v->block].type->fields[v->member].name);
            return;
         case RSLC_ST_BLOCK:
            pr_s(p, pr_msl_instance(p, v->block));
            return;
         case RSLC_ST_BUILTIN:
#ifdef RSLC_EXTENDED
            /* asked where it is read: a fragment discarded by then
             * is a helper */
            if (v->builtin == RSLC_BI_HELPERINVOCATION)
            {
               pr_s(p, "simd_is_helper_thread()");
               return;
            }
#endif
            pr_sym(p, v->name);
            if (p->renamed[v->id])
               pr_s(p, "_g");
            return;
         default:
            if (v->name)
            {
               pr_ident(p, v->name);
               if (p->symfn[v->name->index])
                  pr_s(p, "_v");
            }
            else
               pr_c(p, '_');
            if (p->renamed[v->id])
               pr_s(p, "_g");
            return;
      }
   }
   if (p->hlsl)
   {
      switch (v->storage)
      {
         case RSLC_ST_MEMBER:
            pr_hlsl_member(p, v->block, v->member);
            return;
         case RSLC_ST_BLOCK:
            /* the instance as a whole has no HLSL form */
            rslc_err(p->c, "hlsl: a block used as a value", NULL, v->line);
            p->ok = false;
            return;
         case RSLC_ST_BUILTIN:
            pr_sym(p, v->name);
            return;
         default:
            if (v->name)
            {
               pr_ident(p, v->name);
               /* a local hides a function of its name even in its own
                * initializer */
               if (!v->global && p->symfn[v->name->index])
                  pr_s(p, "_v");
            }
            else
               pr_c(p, '_');
            if (!v->global && (p->lifted[v->id]
                  || (v->init && v->name && pr_reads_namesake(p, v->init, v))))
            {
               /* a local moved to file scope, or one whose initializer
                * reads its namesake: unique by id */
               pr_c(p, '_');
               pr_u(p, v->id);
            }
            return;
      }
   }
   switch (v->storage)
   {
      case RSLC_ST_IN:
         if (nm && p->c->stage == RSLC_STAGE_VERTEX && nm->attr_prefix && v->location != RSLC_UNSET)
         {
            pr_s(p, nm->attr_prefix);
            pr_u(p, v->location);
            return;
         }
         if (nm && p->c->stage == RSLC_STAGE_FRAGMENT && nm->varying_prefix && v->location != RSLC_UNSET)
         {
            pr_s(p, nm->varying_prefix);
            pr_u(p, v->location);
            return;
         }
         break;
      case RSLC_ST_OUT:
         if (nm && p->c->stage == RSLC_STAGE_VERTEX && nm->varying_prefix && v->location != RSLC_UNSET)
         {
            pr_s(p, nm->varying_prefix);
            pr_u(p, v->location);
            return;
         }
         break;
      case RSLC_ST_SAMPLER:
         if (nm && nm->sampler_prefix && v->binding != RSLC_UNSET)
         {
            pr_s(p, nm->sampler_prefix);
            pr_u(p, v->binding);
            return;
         }
         break;
      case RSLC_ST_BLOCK:
      {
         const char *inst = pr_block_instance(p, v->block);
         if (nm && nm->flatten)
         {
            rslc_err(p->c, "glsl: a flattened block used as a value", NULL, v->line);
            p->ok = false;
            return;
         }
         pr_s(p, inst ? inst : v->name->str);
         return;
      }
      case RSLC_ST_MEMBER:
      {
         const char *inst = pr_block_instance(p, v->block);
         if (nm && nm->flatten)
         {
            pr_flat_member(p, v->block, v->member);
            return;
         }
         if (inst)
         {
            pr_s(p, inst);
            pr_c(p, '.');
         }
         pr_ident(p, p->c->prog.blocks[v->block].type->fields[v->member].name);
         return;
      }
      case RSLC_ST_BUILTIN:
         switch (v->builtin)
         {
            case RSLC_BI_VERTEXINDEX:   pr_s(p, "gl_VertexID"); return;
            case RSLC_BI_INSTANCEINDEX: pr_s(p, "gl_InstanceID"); return;
            default: break;
         }
         pr_sym(p, v->name);
         return;
      default:
         break;
   }
   if (v->name)
      pr_ident(p, v->name);
   else
      pr_c(p, '_');
}

/* ---- constants ---- */

static void pr_cval(struct rslc_pr *p, const struct rslc_type *t, const struct rslc_cval *cv)
{
   unsigned i, n = rslc_ty_components(t);
   /* Metal's matrix of scalars is no constant expression, its matrix
    * of columns is: a program-scope constant built from the former
    * needs a global constructor, which Metal refuses */
   bool cols = p->msl && t->kind == RSLC_TY_MAT;
   if (t->kind != RSLC_TY_SCALAR)
   {
      pr_type(p, t);
      pr_c(p, '(');
   }
   for (i = 0; i < n; i++)
   {
      if (cols && i % t->rows == 0)
      {
         if (i)
            pr_s(p, "), ");
         pr_type(p, rslc_type_basic(p->c, RSLC_TY_VEC, (enum rslc_base)t->base, t->rows, 1));
         pr_c(p, '(');
      }
      else if (i)
         pr_s(p, ", ");
      switch (t->base)
      {
         case RSLC_BASE_BOOL: pr_s(p, cv->v[i] ? "true" : "false"); break;
         case RSLC_BASE_INT:  pr_int(p, (int32_t)cv->v[i]); break;
         case RSLC_BASE_UINT: pr_u(p, cv->v[i]); pr_c(p, 'u'); break;
         default:
         {
            float f;
            memcpy(&f, &cv->v[i], sizeof(f));
            pr_float(p, f);
            break;
         }
      }
   }
   if (cols && n)
      pr_c(p, ')');
   if (t->kind != RSLC_TY_SCALAR)
      pr_c(p, ')');
}

/* ---- expressions ---- */

/* Precedence levels, lower binds tighter. */
#define PR_PREC_POSTFIX 1
#define PR_PREC_UNARY   2
#define PR_PREC_MUL     3
#define PR_PREC_ADD     4
#define PR_PREC_SHIFT   5
#define PR_PREC_REL     6
#define PR_PREC_EQ      7
#define PR_PREC_BAND    8
#define PR_PREC_BXOR    9
#define PR_PREC_BOR     10
#define PR_PREC_AND     11
#define PR_PREC_XOR     12
#define PR_PREC_OR      13
#define PR_PREC_COND    14
#define PR_PREC_ASSIGN  15
#define PR_PREC_SEQ     16

static void pr_expr(struct rslc_pr *p, uint32_t node, int ctx);
#ifdef RSLC_EXTENDED
static int  pr_hlsl_buffer_root(struct rslc_pr *p, uint32_t node);
static void pr_hlsl_buffer_name(struct rslc_pr *p, unsigned block);
static void pr_hlsl_buffer_offset(struct rslc_pr *p, uint32_t node, bool std140);
#endif

static const char *pr_binop_str(uint16_t op, int *prec)
{
   switch (op)
   {
      case RSLC_BIN_ADD:    *prec = PR_PREC_ADD;   return "+";
      case RSLC_BIN_SUB:    *prec = PR_PREC_ADD;   return "-";
      case RSLC_BIN_MUL:    *prec = PR_PREC_MUL;   return "*";
      case RSLC_BIN_DIV:    *prec = PR_PREC_MUL;   return "/";
      case RSLC_BIN_MOD:    *prec = PR_PREC_MUL;   return "%";
      case RSLC_BIN_LSHIFT: *prec = PR_PREC_SHIFT; return "<<";
      case RSLC_BIN_RSHIFT: *prec = PR_PREC_SHIFT; return ">>";
      case RSLC_BIN_LT:     *prec = PR_PREC_REL;   return "<";
      case RSLC_BIN_GT:     *prec = PR_PREC_REL;   return ">";
      case RSLC_BIN_LE:     *prec = PR_PREC_REL;   return "<=";
      case RSLC_BIN_GE:     *prec = PR_PREC_REL;   return ">=";
      case RSLC_BIN_EQ:     *prec = PR_PREC_EQ;    return "==";
      case RSLC_BIN_NE:     *prec = PR_PREC_EQ;    return "!=";
      case RSLC_BIN_AND:    *prec = PR_PREC_AND;   return "&&";
      case RSLC_BIN_OR:     *prec = PR_PREC_OR;    return "||";
      case RSLC_BIN_XOR:    *prec = PR_PREC_XOR;   return "^^";
      case RSLC_BIN_BAND:   *prec = PR_PREC_BAND;  return "&";
      case RSLC_BIN_BOR:    *prec = PR_PREC_BOR;   return "|";
      case RSLC_BIN_BXOR:   *prec = PR_PREC_BXOR;  return "^";
      default:              *prec = PR_PREC_SEQ;   return "?";
   }
}

/* HLSL: a sampler2D is a Texture2D and a SamplerState; the state is
 * named after the texture.  Only a variable (a uniform or a parameter)
 * can stand where a sampler is used. */
static void pr_hl_tex(struct rslc_pr *p, uint32_t node, bool state)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
#ifdef RSLC_EXTENDED
   /* an element of a sampler array: the texture and its state alike */
   if (n->op == RSLC_OP_INDEX && rslc_node_at(p->c, n->a)->op == RSLC_OP_VAR)
   {
      pr_hl_tex(p, n->a, state);
      pr_c(p, '[');
      pr_expr(p, n->b, PR_PREC_SEQ);
      pr_c(p, ']');
      return;
   }
#endif
   if (n->op != RSLC_OP_VAR)
   {
      rslc_err(p->c, "hlsl: sampler expression", NULL, n->line);
      p->ok = false;
      return;
   }
   if (state && !p->msl)
      pr_c(p, '_');
   pr_var_name(p, p->c->prog.vars[n->a]);
   if (state)
      pr_s(p, p->msl ? "Smplr" : "_sampler");
}

static void pr_args(struct rslc_pr *p, uint32_t list)
{
   uint32_t i, n = list ? rslc_list_len(p->c, list) : 0;
   pr_c(p, '(');
   for (i = 0; i < n; i++)
   {
      uint32_t a = rslc_list_item(p->c, list, i);
      if (i)
         pr_s(p, ", ");
      if ((p->hlsl || p->msl) && rslc_node_at(p->c, a)->type
            && RSLC_TY_IS_SAMPLER(rslc_node_at(p->c, a)->type->kind))
      {
         pr_hl_tex(p, a, false);
         pr_s(p, ", ");
         pr_hl_tex(p, a, true);
         continue;
      }
      pr_expr(p, a, PR_PREC_ASSIGN);
   }
   pr_c(p, ')');
}

/* Whether a folded value stands in for the node: the same rule the
 * SPIR-V emitter applies, so both outputs carry the same bits. */
static bool pr_fold(struct rslc_pr *p, const struct rslc_node *n, uint32_t node, struct rslc_cval *cv)
{
   if (!n->type)
      return false;
   if (n->op == RSLC_OP_CONST || n->op == RSLC_OP_VAR)
   {
      if (n->op == RSLC_OP_VAR)
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         if (v->storage != RSLC_ST_CONST || !v->init || v->global)
            return false;   /* a global const keeps its name */
      }
   }
   else if (n->op != RSLC_OP_CONSTRUCT && n->op != RSLC_OP_UNARY && n->op != RSLC_OP_BINARY
         && n->op != RSLC_OP_SWIZZLE && n->op != RSLC_OP_CONVERT && n->op != RSLC_OP_BUILTIN
         && n->op != RSLC_OP_MEMBER && n->op != RSLC_OP_INDEX)
      return false;
   if (n->type->kind != RSLC_TY_SCALAR && n->type->kind != RSLC_TY_VEC && n->type->kind != RSLC_TY_MAT)
      return false;
   return rslc_const_eval(p->c, node, cv);
}

/* The remaining arguments of a texture builtin, from index @first. */
static void pr_hl_rest(struct rslc_pr *p, uint32_t list, uint32_t first, uint32_t cnt)
{
   uint32_t i;
   for (i = first; i < cnt; i++)
   {
      pr_s(p, ", ");
      pr_expr(p, rslc_list_item(p->c, list, i), PR_PREC_ASSIGN);
   }
}

/* T.Method(_T_sampler, coord, rest...) */
static void pr_hl_sample(struct rslc_pr *p, uint32_t list, uint32_t cnt,
      const char *method, const char *after_coord)
{
   pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
   pr_c(p, '.');
   pr_s(p, method);
   pr_c(p, '(');
   pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
   pr_s(p, ", ");
   pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
   if (after_coord)
      pr_s(p, after_coord);
   pr_hl_rest(p, list, 2, cnt);
   pr_c(p, ')');
}

/* Whether a lookup that takes its level from its neighbours may be in a
 * loop.  D3DCompile unrolls a loop around one and fails where it can't:
 * these lookups print with RSLC_SAMPLE and RSLC_LEVEL, and the text
 * compiled again with RSLC_RETRY at 2 reads the top level. */
static bool pr_hl_implicit(const struct rslc_pr *p)
{
   return (p->hl_uses & RSLC_HL_LOOP) && (p->loops || !p->in_main);
}

static const struct rslc_type *pr_arg_type(struct rslc_pr *p, uint32_t list, uint32_t i)
{
   return rslc_node_at(p->c, rslc_list_item(p->c, list, i))->type;
}

static void pr_hlsl_builtin(struct rslc_pr *p, const struct rslc_node *n)
{
   unsigned    bfn  = n->a;
   uint32_t    list = n->b;
   uint32_t    cnt  = list ? rslc_list_len(p->c, list) : 0;
   const char *name = NULL;
   bool        cast = false;   /* wrap in the result type */
   bool        vertex = p->c->stage != RSLC_STAGE_FRAGMENT;   /* no implicit level */
   struct rslc_cval cv;

   switch (bfn)
   {
      case RSLC_BFN_ATAN:          name = cnt == 2 ? "atan2" : "atan"; break;
      case RSLC_BFN_INVERSESQRT:   name = "rsqrt"; break;
      case RSLC_BFN_ROUNDEVEN:     name = "round"; break;
      case RSLC_BFN_FRACT:         name = "frac"; break;
      case RSLC_BFN_FLOATBITSTOINT:  name = "asint"; break;
      case RSLC_BFN_FLOATBITSTOUINT: name = "asuint"; break;
      case RSLC_BFN_INTBITSTOFLOAT:
      case RSLC_BFN_UINTBITSTOFLOAT: name = "asfloat"; break;
      case RSLC_BFN_FMA:           name = "mad"; break;
      case RSLC_BFN_BITFIELDREVERSE: name = "reversebits"; break;
      case RSLC_BFN_BITCOUNT:      name = "countbits"; cast = true; break;
      case RSLC_BFN_FINDLSB:       name = "firstbitlow"; cast = true; break;
      case RSLC_BFN_FINDMSB:       name = "firstbithigh"; cast = true; break;
      case RSLC_BFN_SIGN:          name = "sign"; cast = n->type->base == RSLC_BASE_FLOAT; break;
      case RSLC_BFN_DFDX:          name = "ddx"; break;
      case RSLC_BFN_DFDY:          name = "ddy"; break;
      case RSLC_BFN_DFDXFINE:      name = p->version >= 50 ? "ddx_fine" : "ddx"; break;
      case RSLC_BFN_DFDYFINE:      name = p->version >= 50 ? "ddy_fine" : "ddy"; break;
      case RSLC_BFN_DFDXCOARSE:    name = p->version >= 50 ? "ddx_coarse" : "ddx"; break;
      case RSLC_BFN_DFDYCOARSE:    name = p->version >= 50 ? "ddy_coarse" : "ddy"; break;
      case RSLC_BFN_FWIDTH:
      case RSLC_BFN_FWIDTHFINE:
      case RSLC_BFN_FWIDTHCOARSE:  name = "fwidth"; break;
      case RSLC_BFN_PACKUNORM2X16:   name = "rslc_packUnorm2x16"; break;
      case RSLC_BFN_UNPACKUNORM2X16: name = "rslc_unpackUnorm2x16"; break;
      case RSLC_BFN_PACKSNORM2X16:   name = "rslc_packSnorm2x16"; break;
      case RSLC_BFN_UNPACKSNORM2X16: name = "rslc_unpackSnorm2x16"; break;
      case RSLC_BFN_PACKUNORM4X8:    name = "rslc_packUnorm4x8"; break;
      case RSLC_BFN_UNPACKUNORM4X8:  name = "rslc_unpackUnorm4x8"; break;
      case RSLC_BFN_PACKSNORM4X8:    name = "rslc_packSnorm4x8"; break;
      case RSLC_BFN_UNPACKSNORM4X8:  name = "rslc_unpackSnorm4x8"; break;
      case RSLC_BFN_PACKHALF2X16:    name = "rslc_packHalf2x16"; break;
      case RSLC_BFN_UNPACKHALF2X16:  name = "rslc_unpackHalf2x16"; break;
      case RSLC_BFN_BITFIELDEXTRACT:
         name = n->type->base == RSLC_BASE_INT ? "rslc_bfe_i" : "rslc_bfe_u";
         break;
      case RSLC_BFN_BITFIELDINSERT:
         name = "rslc_bfi";
         cast = true;
         break;
      case RSLC_BFN_INVERSE:
      {
         const struct rslc_type *t = pr_arg_type(p, list, 0);
         name = t->cols == 2 ? "rslc_inverse2" : t->cols == 3 ? "rslc_inverse3" : "rslc_inverse4";
         break;
      }
      case RSLC_BFN_MIX:
         if (cnt == 3 && pr_arg_type(p, list, 2)->base == RSLC_BASE_BOOL)
         {
            /* a select: the ternary is componentwise on a bool vector */
            pr_c(p, '(');
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_COND - 1);
            pr_s(p, " ? ");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
            pr_s(p, " : ");
            pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_ASSIGN);
            pr_c(p, ')');
            return;
         }
         name = "lerp";
         break;
      case RSLC_BFN_MOD:
      {
         /* GLSL mod is x - y * floor(x / y), not fmod */
         const struct rslc_type *tx = pr_arg_type(p, list, 0);
         const struct rslc_type *ty = pr_arg_type(p, list, 1);
         pr_s(p, "mod(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_ASSIGN);
         pr_s(p, ", ");
         if (tx->kind == RSLC_TY_VEC && ty->kind == RSLC_TY_SCALAR)
         {
            pr_c(p, '(');
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
            pr_s(p, ").");
            pr_s(p, &"xxxx"[4 - tx->rows]);
         }
         else
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
         pr_c(p, ')');
         return;
      }
      case RSLC_BFN_MATRIXCOMPMULT:
         pr_c(p, '(');
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_MUL);
         pr_s(p, " * ");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_MUL - 1);
         pr_c(p, ')');
         return;
      case RSLC_BFN_LESSTHAN:
      case RSLC_BFN_LESSTHANEQUAL:
      case RSLC_BFN_GREATERTHAN:
      case RSLC_BFN_GREATERTHANEQUAL:
      case RSLC_BFN_EQUAL:
      case RSLC_BFN_NOTEQUAL:
      {
         /* componentwise on vectors, as HLSL's operators are */
         const char *op = bfn == RSLC_BFN_LESSTHAN ? "<" : bfn == RSLC_BFN_LESSTHANEQUAL ? "<="
            : bfn == RSLC_BFN_GREATERTHAN ? ">" : bfn == RSLC_BFN_GREATERTHANEQUAL ? ">="
            : bfn == RSLC_BFN_EQUAL ? "==" : "!=";
         int prec = bfn == RSLC_BFN_EQUAL || bfn == RSLC_BFN_NOTEQUAL ? PR_PREC_EQ : PR_PREC_REL;
         pr_c(p, '(');
         pr_expr(p, rslc_list_item(p->c, list, 0), prec);
         pr_c(p, ' ');
         pr_s(p, op);
         pr_c(p, ' ');
         pr_expr(p, rslc_list_item(p->c, list, 1), prec - 1);
         pr_c(p, ')');
         return;
      }
      case RSLC_BFN_NOT:
         pr_s(p, "(!");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_UNARY);
         pr_c(p, ')');
         return;
      case RSLC_BFN_TEXTURESIZE:
      {
#ifdef RSLC_EXTENDED
         const struct rslc_type *st = pr_arg_type(p, list, 0);
         if (st->kind != RSLC_TY_SAMPLER2D)
         {
            pr_s(p, "rslc_size_x(");
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
            if (cnt > 1)
            {
               pr_s(p, ", uint(");
               pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
               pr_c(p, ')');
            }
            pr_c(p, ')');
            return;
         }
#endif
         pr_s(p, "int2(rslc_size(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ", uint(");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
         pr_s(p, ")))");
         return;
      }
      case RSLC_BFN_TEXTUREQUERYLEVELS:
         pr_s(p, "rslc_levels(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_c(p, ')');
         return;
      case RSLC_BFN_TEXTURE:
         if (vertex)
            pr_hl_sample(p, list, cnt, "SampleLevel", ", 0.0f");
         else if (pr_hl_implicit(p))
            pr_hl_sample(p, list, cnt, cnt == 3 ? "RSLC_SAMPLE_BIAS" : "RSLC_SAMPLE",
                  cnt == 3 ? NULL : " RSLC_LEVEL");
         else
            pr_hl_sample(p, list, cnt, cnt == 3 ? "SampleBias" : "Sample", NULL);
         return;
      case RSLC_BFN_TEXTUREOFFSET:
         /* (s, uv, offset [, bias]): HLSL takes the offset last */
         if (vertex || cnt == 4)
         {
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
            pr_s(p, vertex ? ".SampleLevel(" : pr_hl_implicit(p) ? ".RSLC_SAMPLE_BIAS(" : ".SampleBias(");
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
            pr_s(p, ", ");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
            pr_s(p, ", ");
            if (vertex)
               pr_s(p, "0.0f");
            else
               pr_expr(p, rslc_list_item(p->c, list, 3), PR_PREC_ASSIGN);
            pr_s(p, ", ");
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
            pr_c(p, ')');
         }
         else if (pr_hl_implicit(p))
            pr_hl_sample(p, list, cnt, "RSLC_SAMPLE", " RSLC_LEVEL");
         else
            pr_hl_sample(p, list, cnt, "Sample", NULL);
         return;
      case RSLC_BFN_TEXTUREPROJ:
      {
         const struct rslc_type *ct = pr_arg_type(p, list, 1);
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, vertex ? ".SampleLevel("
               : pr_hl_implicit(p) ? (cnt == 3 ? ".RSLC_SAMPLE_BIAS(" : ".RSLC_SAMPLE(")
               : cnt == 3 ? ".SampleBias(" : ".Sample(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
         pr_s(p, ", (");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
         pr_s(p, ").xy / (");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
         pr_s(p, ct->rows == 4 ? ").w" : ").z");
         if (vertex)
            pr_s(p, ", 0.0f");
         else
         {
            if (cnt == 2 && pr_hl_implicit(p))
               pr_s(p, " RSLC_LEVEL");
            pr_hl_rest(p, list, 2, cnt);
         }
         pr_c(p, ')');
         return;
      }
      case RSLC_BFN_TEXTURELOD:
      case RSLC_BFN_TEXTURELODOFFSET:
         pr_hl_sample(p, list, cnt, "SampleLevel", NULL);
         return;
      case RSLC_BFN_TEXTUREGRAD:
      case RSLC_BFN_TEXTUREGRADOFFSET:
         pr_hl_sample(p, list, cnt, "SampleGrad", NULL);
         return;
      case RSLC_BFN_TEXELFETCH:
      case RSLC_BFN_TEXELFETCHOFFSET:
#ifdef RSLC_EXTENDED
      {
         /* an array takes its level in a fourth coordinate; a
          * multisampled image the sample after the coordinate; a
          * buffer neither */
         const struct rslc_type *st = pr_arg_type(p, list, 0);
         if (st->kind != RSLC_TY_SAMPLER2D)
         {
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
            pr_s(p, st->kind == RSLC_TY_SAMPLER2DARRAY ? ".Load(int4(" : ".Load(");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
            if (st->kind != RSLC_TY_SAMPLERBUFFER)
            {
               pr_s(p, ", ");
               pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
            }
            pr_s(p, st->kind == RSLC_TY_SAMPLER2DARRAY ? "))" : ")");
            return;
         }
      }
#endif
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ".Load(int3(");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
         pr_s(p, ", ");
         pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
         pr_c(p, ')');
         pr_hl_rest(p, list, 3, cnt);
         pr_c(p, ')');
         return;
      case RSLC_BFN_TEXTUREGATHER:
      case RSLC_BFN_TEXTUREGATHEROFFSET:
      {
         /* (s, uv [, offset] [, comp]): the component picks the method;
          * shader model 4.0 has none, and a helper reads the four */
         uint32_t base_args = bfn == RSLC_BFN_TEXTUREGATHER ? 2 : 3;
         uint32_t comp = 0;
         if (cnt > base_args)
         {
            if (!rslc_const_eval(p->c, rslc_list_item(p->c, list, cnt - 1), &cv))
            {
               rslc_err(p->c, "hlsl: textureGather component must be constant", NULL, n->line);
               p->ok = false;
               return;
            }
            comp = cv.v[0] & 3u;
         }
         if (p->version < 41)
         {
            if (n->type->base != RSLC_BASE_FLOAT)
            {
               rslc_err(p->c, "hlsl: shader model 4 gathers no integers", NULL, n->line);
               p->ok = false;
               return;
            }
            pr_s(p, "rslc_gather(");
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
            pr_s(p, ", ");
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
            pr_s(p, ", ");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
            pr_s(p, ", ");
            if (base_args == 3)
               pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
            else
               pr_s(p, "int2(0, 0)");
            pr_s(p, ", ");
            pr_u(p, comp);
            pr_c(p, ')');
            return;
         }
         pr_hl_sample(p, list, base_args, comp == 0 ? "GatherRed" : comp == 1 ? "GatherGreen"
               : comp == 2 ? "GatherBlue" : "GatherAlpha", NULL);
         return;
      }
      case RSLC_BFN_ASINH:
      case RSLC_BFN_ACOSH:
      case RSLC_BFN_ATANH:
      case RSLC_BFN_FREXP:
      case RSLC_BFN_OUTERPRODUCT:
      case RSLC_BFN_UADDCARRY:
      case RSLC_BFN_USUBBORROW:
      case RSLC_BFN_UMULEXTENDED:
      case RSLC_BFN_IMULEXTENDED:
      case RSLC_BFN_TEXTUREQUERYLOD:
      case RSLC_BFN_TEXTUREPROJOFFSET:
      case RSLC_BFN_TEXTUREPROJLOD:
      case RSLC_BFN_TEXTUREPROJLODOFFSET:
      case RSLC_BFN_TEXTUREPROJGRAD:
      case RSLC_BFN_TEXTUREPROJGRADOFFSET:
#ifdef RSLC_EXTENDED
      case RSLC_BFN_IMAGESIZE:
#endif
         rslc_err(p->c, "hlsl: no form of this builtin", rslc_bfn_name(bfn), n->line);
         p->ok = false;
         return;
#ifdef RSLC_EXTENDED
      case RSLC_BFN_ATOMICADD:
      case RSLC_BFN_ATOMICMIN:
      case RSLC_BFN_ATOMICMAX:
      case RSLC_BFN_ATOMICAND:
      case RSLC_BFN_ATOMICOR:
      case RSLC_BFN_ATOMICXOR:
      case RSLC_BFN_ATOMICEXCHANGE:
      case RSLC_BFN_ATOMICCOMPSWAP:
      {
         uint32_t mem = rslc_list_item(p->c, list, 0);
         int      blk = pr_hlsl_buffer_root(p, mem);
         uint32_t k;
         if (blk < 0)
         {
            rslc_err(p->c, "hlsl: an atomic on anything but a storage buffer", NULL, n->line);
            p->ok = false;
            return;
         }
         pr_s(p, "rslc_");
         pr_hlsl_buffer_name(p, (unsigned)blk);
         pr_c(p, '_');
         pr_s(p, rslc_bfn_name(bfn));
         pr_s(p, n->type->base == RSLC_BASE_INT ? "_i(" : "_u(");
         pr_hlsl_buffer_offset(p, mem, p->c->prog.blocks[blk].std140);
         for (k = 1; k < cnt; k++)
         {
            pr_s(p, ", ");
            pr_expr(p, rslc_list_item(p->c, list, k), PR_PREC_ASSIGN);
         }
         pr_c(p, ')');
         return;
      }
      case RSLC_BFN_BARRIER:
         pr_s(p, "GroupMemoryBarrierWithGroupSync()");
         return;
      case RSLC_BFN_MEMORYBARRIERSHARED:
      case RSLC_BFN_GROUPMEMORYBARRIER:
         pr_s(p, "GroupMemoryBarrier()");
         return;
      case RSLC_BFN_MEMORYBARRIER:
         pr_s(p, "AllMemoryBarrier()");
         return;
      case RSLC_BFN_MEMORYBARRIERBUFFER:
      case RSLC_BFN_MEMORYBARRIERIMAGE:
         pr_s(p, "DeviceMemoryBarrier()");
         return;
      case RSLC_BFN_IMAGESTORE:
      case RSLC_BFN_IMAGELOAD:
      {
         /* image[uintN(coord)], read or assigned */
         const struct rslc_type *ct = pr_arg_type(p, list, 1);
         pr_c(p, '(');
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_ASSIGN);
         pr_s(p, ct->rows == 3 ? "[uint3(" : "[uint2(");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
         pr_s(p, ")]");
         if (bfn == RSLC_BFN_IMAGESTORE)
         {
            pr_s(p, " = ");
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
         }
         pr_c(p, ')');
         return;
      }
#endif
      default:
         name = rslc_bfn_name(bfn);
         break;
   }
   if (cast)
   {
      pr_type(p, n->type);
      pr_c(p, '(');
   }
   pr_s(p, name);
   pr_args(p, list);
   if (cast)
      pr_c(p, ')');
}

#ifdef RSLC_EXTENDED
/* MSL: where in an array, as two arguments: the layer goes apart, rounded
 * as GLSL has it */
static void pr_ms_layered(struct rslc_pr *p, uint32_t uv)
{
   pr_c(p, '(');
   pr_expr(p, uv, PR_PREC_SEQ);
   pr_s(p, ").xy, uint(rint((");
   pr_expr(p, uv, PR_PREC_SEQ);
   pr_s(p, ").z))");
}
#endif

/* MSL: where a texture is sampled */
static void pr_ms_coord(struct rslc_pr *p, uint32_t list)
{
   uint32_t uv = rslc_list_item(p->c, list, 1);
#ifdef RSLC_EXTENDED
   if (rslc_node_at(p->c, rslc_list_item(p->c, list, 0))->type->kind == RSLC_TY_SAMPLER2DARRAY)
   {
      pr_ms_layered(p, uv);
      return;
   }
#endif
   pr_expr(p, uv, PR_PREC_ASSIGN);
}

/* MSL: T.sample(TSmplr, coord, <after>, rest...) where @after names
 * the level / bias / gradient of argument @arg (0: none). */
static void pr_ms_sample(struct rslc_pr *p, uint32_t list, uint32_t cnt,
      const char *method, const char *after, uint32_t arg, uint32_t arg2,
      uint32_t offset_arg)
{
   pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
   pr_c(p, '.');
   pr_s(p, method);
   pr_c(p, '(');
   pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
   pr_s(p, ", ");
   pr_ms_coord(p, list);
   if (after)
   {
      pr_s(p, ", ");
      pr_s(p, after);
      pr_c(p, '(');
      if (arg)
         pr_expr(p, rslc_list_item(p->c, list, arg), PR_PREC_ASSIGN);
      else
         pr_s(p, "0.0");
      if (arg2)
      {
         pr_s(p, ", ");
         pr_expr(p, rslc_list_item(p->c, list, arg2), PR_PREC_ASSIGN);
      }
      pr_c(p, ')');
   }
   if (offset_arg && offset_arg < cnt)
   {
      pr_s(p, ", ");
      pr_expr(p, rslc_list_item(p->c, list, offset_arg), PR_PREC_ASSIGN);
   }
   pr_c(p, ')');
}

#ifdef RSLC_EXTENDED
/* MSL: T.sample(TSmplr, uv.xy, layer [, after(arg)]) for an array,
 * the layer rounded as GLSL rounds it. */
static void pr_ms_sample_array(struct rslc_pr *p, uint32_t list, const char *after, uint32_t arg)
{
   pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
   pr_s(p, ".sample(");
   pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
   pr_s(p, ", ");
   pr_ms_layered(p, rslc_list_item(p->c, list, 1));
   if (after)
   {
      pr_s(p, ", ");
      pr_s(p, after);
      pr_c(p, '(');
      if (arg)
         pr_expr(p, rslc_list_item(p->c, list, arg), PR_PREC_ASSIGN);
      else
         pr_s(p, "0.0");
      pr_c(p, ')');
   }
   pr_c(p, ')');
}
#endif

static void pr_msl_builtin(struct rslc_pr *p, const struct rslc_node *n)
{
   unsigned    bfn  = n->a;
   uint32_t    list = n->b;
   uint32_t    cnt  = list ? rslc_list_len(p->c, list) : 0;
   const char *name = NULL;
   bool        vertex = p->c->stage != RSLC_STAGE_FRAGMENT;   /* no implicit level */
   struct rslc_cval cv;

   switch (bfn)
   {
      case RSLC_BFN_ATAN:          name = cnt == 2 ? "atan2" : "atan"; break;
      case RSLC_BFN_INVERSESQRT:   name = "rsqrt"; break;
      case RSLC_BFN_ROUNDEVEN:     name = "rint"; break;
      case RSLC_BFN_POW:
      {
         /* fast-math pow() takes |x|; powr() leaves x < 0 undefined
          * as GLSL does, but a constant base >= 0 keeps the more exact pow() */
         unsigned i, ncomp = 0;
         name = "powr";
         if (cnt == 2 && rslc_const_eval(p->c, rslc_list_item(p->c, list, 0), &cv))
         {
            ncomp = rslc_ty_components(cv.type);
            for (i = 0; i < ncomp; i++)
               if (!(cv.d[i] >= 0.0))
                  break;
            if (i == ncomp)
               name = "pow";
         }
         break;
      }
      case RSLC_BFN_DFDX:
      case RSLC_BFN_DFDXFINE:
      case RSLC_BFN_DFDXCOARSE:    name = "dfdx"; break;
      case RSLC_BFN_DFDY:
      case RSLC_BFN_DFDYFINE:
      case RSLC_BFN_DFDYCOARSE:    name = "dfdy"; break;
      case RSLC_BFN_FWIDTH:
      case RSLC_BFN_FWIDTHFINE:
      case RSLC_BFN_FWIDTHCOARSE:  name = "fwidth"; break;
      case RSLC_BFN_BITCOUNT:      name = "popcount"; break;
      case RSLC_BFN_BITFIELDEXTRACT: name = "rslc_extract_bits"; break;
      case RSLC_BFN_BITFIELDINSERT:  name = "rslc_insert_bits"; break;
      case RSLC_BFN_BITFIELDREVERSE: name = "reverse_bits"; break;
      case RSLC_BFN_FINDLSB:       name = "rslc_findlsb"; break;
      case RSLC_BFN_FINDMSB:       name = "rslc_findmsb"; break;
      case RSLC_BFN_PACKUNORM2X16:   name = "pack_float_to_unorm2x16"; break;
      case RSLC_BFN_UNPACKUNORM2X16: name = "unpack_unorm2x16_to_float"; break;
      case RSLC_BFN_PACKSNORM2X16:   name = "pack_float_to_snorm2x16"; break;
      case RSLC_BFN_UNPACKSNORM2X16: name = "unpack_snorm2x16_to_float"; break;
      case RSLC_BFN_PACKUNORM4X8:    name = "pack_float_to_unorm4x8"; break;
      case RSLC_BFN_UNPACKUNORM4X8:  name = "unpack_unorm4x8_to_float"; break;
      case RSLC_BFN_PACKSNORM4X8:    name = "pack_float_to_snorm4x8"; break;
      case RSLC_BFN_UNPACKSNORM4X8:  name = "unpack_snorm4x8_to_float"; break;
      case RSLC_BFN_PACKHALF2X16:
         pr_s(p, "as_type<uint>(half2(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_SEQ);
         pr_s(p, "))");
         return;
      case RSLC_BFN_UNPACKHALF2X16:
         pr_s(p, "float2(as_type<half2>(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_SEQ);
         pr_s(p, "))");
         return;
      case RSLC_BFN_FLOATBITSTOINT:
      case RSLC_BFN_FLOATBITSTOUINT:
      case RSLC_BFN_INTBITSTOFLOAT:
      case RSLC_BFN_UINTBITSTOFLOAT:
         pr_s(p, "as_type<");
         pr_type(p, n->type);
         pr_s(p, ">(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_SEQ);
         pr_c(p, ')');
         return;
      case RSLC_BFN_RADIANS:
      case RSLC_BFN_DEGREES:
         pr_c(p, '(');
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_MUL);
         pr_s(p, bfn == RSLC_BFN_RADIANS ? " * 0.0174532924" : " * 57.2957802");
         pr_c(p, ')');
         return;
      case RSLC_BFN_LENGTH:
      case RSLC_BFN_DISTANCE:
      case RSLC_BFN_DOT:
      case RSLC_BFN_NORMALIZE:
         /* Metal has these for vectors only; of scalars they are |x|,
          * |a - b|, a * b and sign(x) */
         if (pr_arg_type(p, list, 0)->kind == RSLC_TY_SCALAR)
         {
            pr_s(p, bfn == RSLC_BFN_DOT ? "(" : bfn == RSLC_BFN_NORMALIZE ? "sign(" : "abs(");
            pr_expr(p, rslc_list_item(p->c, list, 0),
                  cnt == 2 ? PR_PREC_MUL : PR_PREC_SEQ);
            if (cnt == 2)
            {
               pr_s(p, bfn == RSLC_BFN_DOT ? " * " : " - ");
               pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_MUL);
            }
            pr_c(p, ')');
            return;
         }
         name = rslc_bfn_name(bfn);
         break;
      case RSLC_BFN_MOD:
         name = "mod";   /* the helper: x - y * floor(x / y) */
         break;
      case RSLC_BFN_MATRIXCOMPMULT:
         name = "rslc_cmul";
         break;
      case RSLC_BFN_INVERSE:
      {
         const struct rslc_type *t = pr_arg_type(p, list, 0);
         name = t->cols == 2 ? "rslc_inverse2" : t->cols == 3 ? "rslc_inverse3" : "rslc_inverse4";
         break;
      }
      case RSLC_BFN_MIX:
         if (cnt == 3 && pr_arg_type(p, list, 2)->base == RSLC_BASE_BOOL)
         {
            name = "select";   /* (a, b, c): b where c */
            break;
         }
         name = "mix";
         break;
      case RSLC_BFN_LESSTHAN:
      case RSLC_BFN_LESSTHANEQUAL:
      case RSLC_BFN_GREATERTHAN:
      case RSLC_BFN_GREATERTHANEQUAL:
      case RSLC_BFN_EQUAL:
      case RSLC_BFN_NOTEQUAL:
      {
         const char *op = bfn == RSLC_BFN_LESSTHAN ? "<" : bfn == RSLC_BFN_LESSTHANEQUAL ? "<="
            : bfn == RSLC_BFN_GREATERTHAN ? ">" : bfn == RSLC_BFN_GREATERTHANEQUAL ? ">="
            : bfn == RSLC_BFN_EQUAL ? "==" : "!=";
         int prec = bfn == RSLC_BFN_EQUAL || bfn == RSLC_BFN_NOTEQUAL ? PR_PREC_EQ : PR_PREC_REL;
         pr_c(p, '(');
         pr_expr(p, rslc_list_item(p->c, list, 0), prec);
         pr_c(p, ' ');
         pr_s(p, op);
         pr_c(p, ' ');
         pr_expr(p, rslc_list_item(p->c, list, 1), prec - 1);
         pr_c(p, ')');
         return;
      }
      case RSLC_BFN_NOT:
         pr_s(p, "(!");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_UNARY);
         pr_c(p, ')');
         return;
      case RSLC_BFN_TEXTURESIZE:
#ifdef RSLC_EXTENDED
      {
         const struct rslc_type *st = pr_arg_type(p, list, 0);
         if (st->kind == RSLC_TY_SAMPLERBUFFER)
         {
            pr_s(p, "int(");
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
            pr_s(p, ".get_width())");
            return;
         }
         if (st->kind == RSLC_TY_SAMPLER2DARRAY || st->kind == RSLC_TY_SAMPLER2DMSARRAY)
         {
            bool ms = st->kind == RSLC_TY_SAMPLER2DMSARRAY;
            unsigned k;
            pr_s(p, "int3(");
            for (k = 0; k < 3; k++)
            {
               if (k)
                  pr_s(p, ", ");
               pr_s(p, "int(");
               pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
               pr_s(p, k == 0 ? ".get_width(" : k == 1 ? ".get_height(" : ".get_array_size(");
               if (k < 2 && !ms)
               {
                  pr_s(p, "uint(");
                  pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
                  pr_c(p, ')');
               }
               pr_s(p, "))");
            }
            pr_c(p, ')');
            return;
         }
      }
#endif
         pr_s(p, "rslc_size(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ", uint(");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
         pr_s(p, "))");
         return;
      case RSLC_BFN_TEXTUREQUERYLEVELS:
         pr_s(p, "int(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ".get_num_mip_levels())");
         return;
      case RSLC_BFN_TEXTURE:
#ifdef RSLC_EXTENDED
         if (pr_arg_type(p, list, 0)->kind == RSLC_TY_SAMPLER2DARRAY)
         {
            pr_ms_sample_array(p, list, vertex ? "level" : cnt == 3 ? "bias" : NULL,
                  cnt == 3 ? 2 : 0);
            return;
         }
#endif
         if (vertex)
            pr_ms_sample(p, list, cnt, "sample", "level", 0, 0, 0);
         else if (cnt == 3)
            pr_ms_sample(p, list, cnt, "sample", "bias", 2, 0, 0);
         else
            pr_ms_sample(p, list, cnt, "sample", NULL, 0, 0, 0);
         return;
      case RSLC_BFN_TEXTUREOFFSET:
         /* (s, uv, offset [, bias]) */
         if (vertex)
            pr_ms_sample(p, list, cnt, "sample", "level", 0, 0, 2);
         else if (cnt == 4)
            pr_ms_sample(p, list, cnt, "sample", "bias", 3, 0, 2);
         else
            pr_ms_sample(p, list, cnt, "sample", NULL, 0, 0, 2);
         return;
      case RSLC_BFN_TEXTURELOD:
#ifdef RSLC_EXTENDED
         if (pr_arg_type(p, list, 0)->kind == RSLC_TY_SAMPLER2DARRAY)
         {
            pr_ms_sample_array(p, list, "level", 2);
            return;
         }
#endif
         pr_ms_sample(p, list, cnt, "sample", "level", 2, 0, 0);
         return;
      case RSLC_BFN_TEXTURELODOFFSET:
         pr_ms_sample(p, list, cnt, "sample", "level", 2, 0, 3);
         return;
      case RSLC_BFN_TEXTUREGRAD:
         pr_ms_sample(p, list, cnt, "sample", "gradient2d", 2, 3, 0);
         return;
      case RSLC_BFN_TEXTUREGRADOFFSET:
         pr_ms_sample(p, list, cnt, "sample", "gradient2d", 2, 3, 4);
         return;
      case RSLC_BFN_TEXTUREPROJ:
      {
         const struct rslc_type *ct = pr_arg_type(p, list, 1);
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ".sample(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
         pr_s(p, ", (");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
         pr_s(p, ").xy / (");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
         pr_s(p, ct->rows == 4 ? ").w" : ").z");
         if (vertex)
            pr_s(p, ", level(0.0)");
         else if (cnt == 3)
         {
            pr_s(p, ", bias(");
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
            pr_c(p, ')');
         }
         pr_c(p, ')');
         return;
      }
      case RSLC_BFN_TEXELFETCH:
      case RSLC_BFN_TEXELFETCHOFFSET:
#ifdef RSLC_EXTENDED
      {
         /* an array: (xy, layer, level); multisampled: (xy, layer,
          * sample); a buffer: the element */
         const struct rslc_type *st = pr_arg_type(p, list, 0);
         if (st->kind != RSLC_TY_SAMPLER2D)
         {
            if (bfn == RSLC_BFN_TEXELFETCHOFFSET)
            {
               rslc_err(p->c, "msl: no form of this builtin", rslc_bfn_name(bfn), n->line);
               p->ok = false;
               return;
            }
            pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
            if (st->kind == RSLC_TY_SAMPLERBUFFER)
            {
               pr_s(p, ".read(uint(");
               pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
               pr_s(p, "))");
               return;
            }
            pr_s(p, ".read(uint2((");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
            pr_s(p, ").xy), uint((");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
            pr_s(p, ").z), uint(");
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_SEQ);
            pr_s(p, "))");
            return;
         }
      }
#endif
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ".read(uint2(");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ADD);
         if (cnt == 4)
         {
            pr_s(p, " + ");
            pr_expr(p, rslc_list_item(p->c, list, 3), PR_PREC_ADD - 1);
         }
         pr_s(p, "), uint(");
         pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_SEQ);
         pr_s(p, "))");
         return;
      case RSLC_BFN_TEXTUREGATHER:
      case RSLC_BFN_TEXTUREGATHEROFFSET:
      {
         /* (s, uv [, offset] [, comp]) */
         uint32_t base_args = bfn == RSLC_BFN_TEXTUREGATHER ? 2 : 3;
         uint32_t comp = 0;
         if (cnt > base_args)
         {
            if (!rslc_const_eval(p->c, rslc_list_item(p->c, list, cnt - 1), &cv))
            {
               rslc_err(p->c, "msl: textureGather component must be constant", NULL, n->line);
               p->ok = false;
               return;
            }
            comp = cv.v[0] & 3u;
         }
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), false);
         pr_s(p, ".gather(");
         pr_hl_tex(p, rslc_list_item(p->c, list, 0), true);
         pr_s(p, ", ");
         pr_ms_coord(p, list);
         pr_s(p, ", ");
         if (base_args == 3)
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
         else
            pr_s(p, "int2(0)");
         pr_s(p, comp == 0 ? ", component::x)" : comp == 1 ? ", component::y)"
               : comp == 2 ? ", component::z)" : ", component::w)");
         return;
      }
      case RSLC_BFN_OUTERPRODUCT:
      case RSLC_BFN_UADDCARRY:
      case RSLC_BFN_USUBBORROW:
      case RSLC_BFN_UMULEXTENDED:
      case RSLC_BFN_IMULEXTENDED:
      case RSLC_BFN_TEXTUREQUERYLOD:
      case RSLC_BFN_TEXTUREPROJOFFSET:
      case RSLC_BFN_TEXTUREPROJLOD:
      case RSLC_BFN_TEXTUREPROJLODOFFSET:
      case RSLC_BFN_TEXTUREPROJGRAD:
      case RSLC_BFN_TEXTUREPROJGRADOFFSET:
#ifdef RSLC_EXTENDED
      case RSLC_BFN_ATOMICCOMPSWAP:
#endif
         rslc_err(p->c, "msl: no form of this builtin", rslc_bfn_name(bfn), n->line);
         p->ok = false;
         return;
#ifdef RSLC_EXTENDED
      case RSLC_BFN_ATOMICADD:
      case RSLC_BFN_ATOMICMIN:
      case RSLC_BFN_ATOMICMAX:
      case RSLC_BFN_ATOMICAND:
      case RSLC_BFN_ATOMICOR:
      case RSLC_BFN_ATOMICXOR:
      case RSLC_BFN_ATOMICEXCHANGE:
         /* on a storage buffer member, as SPIRV-Cross writes them */
         pr_s(p, bfn == RSLC_BFN_ATOMICADD ? "atomic_fetch_add_explicit("
               : bfn == RSLC_BFN_ATOMICMIN ? "atomic_fetch_min_explicit("
               : bfn == RSLC_BFN_ATOMICMAX ? "atomic_fetch_max_explicit("
               : bfn == RSLC_BFN_ATOMICAND ? "atomic_fetch_and_explicit("
               : bfn == RSLC_BFN_ATOMICOR ? "atomic_fetch_or_explicit("
               : bfn == RSLC_BFN_ATOMICXOR ? "atomic_fetch_xor_explicit("
               : "atomic_exchange_explicit(");
         pr_s(p, n->type->base == RSLC_BASE_INT ? "(volatile device atomic_int*)&"
               : "(volatile device atomic_uint*)&");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_UNARY);
         pr_s(p, ", ");
         pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_ASSIGN);
         pr_s(p, ", memory_order_relaxed)");
         return;
      case RSLC_BFN_BARRIER:
      case RSLC_BFN_MEMORYBARRIERSHARED:
      case RSLC_BFN_GROUPMEMORYBARRIER:
         pr_s(p, "threadgroup_barrier(mem_flags::mem_threadgroup)");
         return;
      case RSLC_BFN_MEMORYBARRIER:
         pr_s(p, "threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup"
               " | mem_flags::mem_texture)");
         return;
      case RSLC_BFN_MEMORYBARRIERBUFFER:
         pr_s(p, "threadgroup_barrier(mem_flags::mem_device)");
         return;
      case RSLC_BFN_MEMORYBARRIERIMAGE:
         pr_s(p, "threadgroup_barrier(mem_flags::mem_texture)");
         return;
      case RSLC_BFN_IMAGESTORE:
      case RSLC_BFN_IMAGELOAD:
      {
         /* (image, coord [, texel]): an array's layer goes apart */
         const struct rslc_type *it = pr_arg_type(p, list, 0);
         bool arr = it->kind == RSLC_TY_IMAGE2DARRAY;
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_POSTFIX);
         if (bfn == RSLC_BFN_IMAGESTORE)
         {
            pr_s(p, ".write(");
            pr_expr(p, rslc_list_item(p->c, list, 2), PR_PREC_ASSIGN);
            pr_s(p, ", ");
         }
         else
            pr_s(p, ".read(");
         if (arr)
         {
            pr_s(p, "uint2((");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
            pr_s(p, ").xy), uint((");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
            pr_s(p, ").z))");
         }
         else
         {
            pr_s(p, "uint2(");
            pr_expr(p, rslc_list_item(p->c, list, 1), PR_PREC_SEQ);
            pr_s(p, "))");
         }
         return;
      }
      case RSLC_BFN_SUBPASSLOAD:
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_POSTFIX);
         return;
      case RSLC_BFN_SUBGROUPELECT:
         pr_s(p, "simd_is_first()");
         return;
      case RSLC_BFN_SUBGROUPMIN:
      case RSLC_BFN_SUBGROUPMAX:
         pr_s(p, bfn == RSLC_BFN_SUBGROUPMIN ? "simd_min(" : "simd_max(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_SEQ);
         pr_c(p, ')');
         return;
      case RSLC_BFN_IMAGESIZE:
      {
         const struct rslc_type *it = pr_arg_type(p, list, 0);
         pr_s(p, it->kind == RSLC_TY_IMAGE2DARRAY ? "int3(int(" : "int2(int(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_POSTFIX);
         pr_s(p, ".get_width()), int(");
         pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_POSTFIX);
         pr_s(p, ".get_height())");
         if (it->kind == RSLC_TY_IMAGE2DARRAY)
         {
            pr_s(p, ", int(");
            pr_expr(p, rslc_list_item(p->c, list, 0), PR_PREC_POSTFIX);
            pr_s(p, ".get_array_size())");
         }
         pr_c(p, ')');
         return;
      }
#endif
      default:
         name = rslc_bfn_name(bfn);
         break;
   }
   pr_s(p, name);
   pr_args(p, list);
}

static void pr_builtin(struct rslc_pr *p, const struct rslc_node *n)
{
   unsigned bfn = n->a;
   if (p->hlsl)
   {
      pr_hlsl_builtin(p, n);
      return;
   }
   if (p->msl)
   {
      pr_msl_builtin(p, n);
      return;
   }
#ifdef RSLC_EXTENDED
   /* the framebuffer's value: the inout output, or ARM's built-in */
   if (bfn == RSLC_BFN_SUBPASSLOAD)
   {
      if (p->fb_out)
         pr_var_name(p, p->fb_out);
      else
         pr_s(p, "gl_LastFragColorARM");
      return;
   }
#endif
   /* fma() needs GLSL 4.00 / ES 3.20; below that it is written out */
   if (bfn == RSLC_BFN_FMA && ((!p->es && p->version < 400) || (p->es && p->version < 320)))
   {
      pr_c(p, '(');
      pr_expr(p, rslc_list_item(p->c, n->b, 0), PR_PREC_MUL);
      pr_s(p, " * ");
      pr_expr(p, rslc_list_item(p->c, n->b, 1), PR_PREC_MUL - 1);
      pr_s(p, " + ");
      pr_expr(p, rslc_list_item(p->c, n->b, 2), PR_PREC_ADD - 1);
      pr_c(p, ')');
      return;
   }
   if (     (bfn == RSLC_BFN_TEXTUREGATHER || bfn == RSLC_BFN_TEXTUREGATHEROFFSET)
         && pr_es_helper(p, n))
   {
      /* the one function takes every argument that a form may leave out */
      uint32_t cnt = rslc_list_len(p->c, n->b);
      uint32_t at  = 2;
      pr_s(p, "rslc_textureGather(");
      pr_expr(p, rslc_list_item(p->c, n->b, 0), PR_PREC_ASSIGN);
      pr_s(p, ", ");
      pr_expr(p, rslc_list_item(p->c, n->b, 1), PR_PREC_ASSIGN);
      pr_s(p, ", ");
      if (bfn == RSLC_BFN_TEXTUREGATHEROFFSET)
         pr_expr(p, rslc_list_item(p->c, n->b, at++), PR_PREC_ASSIGN);
      else
         pr_s(p, "ivec2(0)");
      pr_s(p, ", ");
      if (at < cnt)
         pr_expr(p, rslc_list_item(p->c, n->b, at), PR_PREC_ASSIGN);
      else
         pr_c(p, '0');
      pr_c(p, ')');
      return;
   }
   if ((bfn == RSLC_BFN_TEXTUREGATHER || bfn == RSLC_BFN_TEXTUREGATHEROFFSET)
         && (!p->es && p->version < 400))
   {
      /* the component argument needs ARB_gpu_shader5; a constant 0 is
       * the default and is left out, as GL_ARB_texture_gather allows */
      uint32_t cnt  = rslc_list_len(p->c, n->b);
      uint32_t last = cnt ? rslc_list_item(p->c, n->b, cnt - 1) : 0;
      struct rslc_cval cv;
      unsigned base_args = bfn == RSLC_BFN_TEXTUREGATHER ? 2 : 3;
      if (cnt == base_args + 1 && rslc_const_eval(p->c, last, &cv) && cv.v[0] == 0)
      {
         uint32_t i;
         pr_s(p, rslc_bfn_name(bfn));
         pr_c(p, '(');
         for (i = 0; i < base_args; i++)
         {
            if (i)
               pr_s(p, ", ");
            pr_expr(p, rslc_list_item(p->c, n->b, i), PR_PREC_ASSIGN);
         }
         pr_c(p, ')');
         return;
      }
   }
   /* ES has no control of a derivative: the plain one may be either */
   if (p->es && bfn >= RSLC_BFN_DFDXFINE && bfn <= RSLC_BFN_FWIDTHCOARSE)
      bfn = RSLC_BFN_DFDX + (bfn - RSLC_BFN_DFDXFINE) % 3;
   if (pr_es_helper(p, n))
      pr_s(p, "rslc_");
   /* the extension spells it apart from GLSL 4.00 */
   pr_s(p, bfn == RSLC_BFN_TEXTUREQUERYLOD && !p->es && p->version < 400
         ? "textureQueryLOD" : rslc_bfn_name(bfn));
   pr_args(p, n->b);
}

static bool pr_is_aggregate(const struct rslc_type *t)
{
   return t && (t->kind == RSLC_TY_ARRAY || t->kind == RSLC_TY_STRUCT);
}

/* HLSL: the temporary an aggregate constructor was hoisted into, or
 * RSLC_UNSET. */
static uint32_t pr_hoisted(struct rslc_pr *p, uint32_t node)
{
   uint32_t i;
   for (i = 0; i < p->nhoist; i += 2)
      if (p->hoist[i] == node)
         return p->hoist[i + 1];
   return RSLC_UNSET;
}

static void pr_temp_name(struct rslc_pr *p, uint32_t temp)
{
   pr_s(p, "_rslc_t");
   pr_u(p, temp);
}

/* HLSL: an aggregate constructor as an initialiser list, nested
 * aggregates as nested lists. */
static void pr_initlist(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
   /* metal::array is a struct around the elements: one brace for it,
    * one for them */
   bool twice = p->msl && n->type->kind == RSLC_TY_ARRAY;
   pr_s(p, twice ? "{{ " : "{ ");
   for (i = 0; i < cnt; i++)
   {
      uint32_t an = rslc_list_item(p->c, n->b, i);
      const struct rslc_node *a = rslc_node_at(p->c, an);
      if (i)
         pr_s(p, ", ");
      if (a->op == RSLC_OP_CONSTRUCT && pr_is_aggregate(a->type) && pr_hoisted(p, an) == RSLC_UNSET)
         pr_initlist(p, an);
      else
         pr_expr(p, an, PR_PREC_ASSIGN);
   }
   pr_s(p, twice ? " }}" : " }");
}

/* HLSL: a value of another base as a bool, spelled as the comparison
 * HLSL compilers agree on. */
static bool pr_hlsl_to_bool(struct rslc_pr *p, const struct rslc_type *t, uint32_t an)
{
   const struct rslc_type *at = rslc_node_at(p->c, an)->type;
   if (t->base != RSLC_BASE_BOOL || at->base == RSLC_BASE_BOOL
         || (t->kind != RSLC_TY_SCALAR && t->kind != RSLC_TY_VEC)
         || (at->kind != RSLC_TY_SCALAR && at->kind != RSLC_TY_VEC)
         || rslc_ty_components(at) != rslc_ty_components(t))
      return false;
   pr_c(p, '(');
   pr_expr(p, an, PR_PREC_EQ);
   pr_s(p, at->base == RSLC_BASE_FLOAT ? " != 0.0f" : at->base == RSLC_BASE_UINT ? " != 0u" : " != 0");
   if (at->kind == RSLC_TY_VEC)
   {
      pr_s(p, ".");
      pr_s(p, &"xxxx"[4 - at->rows]);
   }
   pr_c(p, ')');
   return true;
}

/* HLSL: a vector or matrix constructor.  HLSL's constructors take
 * exactly the components they need, with no scalar splat and no
 * truncation, and a matrix from one scalar or one matrix is spelled
 * out. */
static void pr_hlsl_construct(struct rslc_pr *p, const struct rslc_node *n)
{
   const struct rslc_type *t = n->type;
   uint32_t cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
   unsigned need = rslc_ty_components(t);
   unsigned have = 0, i;
   static const char comps[] = "xyzw";

   if (cnt == 1)
   {
      uint32_t an = rslc_list_item(p->c, n->b, 0);
      const struct rslc_type *at = rslc_node_at(p->c, an)->type;
      if (pr_hlsl_to_bool(p, t, an))
         return;
      if (t->kind == RSLC_TY_VEC && at->kind == RSLC_TY_SCALAR)
      {
         /* a splat */
         if (at->base != t->base)
         {
            pr_type(p, t);
            pr_c(p, '(');
         }
         pr_c(p, '(');
         pr_expr(p, an, PR_PREC_SEQ);
         pr_s(p, ").");
         pr_s(p, &"xxxx"[4 - t->rows]);
         if (at->base != t->base)
            pr_c(p, ')');
         return;
      }
      if ((t->kind == RSLC_TY_VEC || t->kind == RSLC_TY_SCALAR) && at->kind == RSLC_TY_VEC
            && at->rows > (t->kind == RSLC_TY_VEC ? t->rows : 1))
      {
         /* the leading components */
         unsigned keep = t->kind == RSLC_TY_VEC ? t->rows : 1;
         if (at->base != t->base)
         {
            pr_type(p, t);
            pr_c(p, '(');
         }
         pr_c(p, '(');
         pr_expr(p, an, PR_PREC_SEQ);
         pr_s(p, ").");
         for (i = 0; i < keep; i++)
            pr_c(p, comps[i]);
         if (at->base != t->base)
            pr_c(p, ')');
         return;
      }
      if (t->kind == RSLC_TY_MAT && at->kind == RSLC_TY_SCALAR)
      {
         /* the scalar on the diagonal */
         unsigned r, cc;
         pr_type(p, t);
         pr_c(p, '(');
         for (cc = 0; cc < t->cols; cc++)
            for (r = 0; r < t->rows; r++)
            {
               if (cc || r)
                  pr_s(p, ", ");
               if (cc == r)
               {
                  pr_c(p, '(');
                  pr_expr(p, an, PR_PREC_SEQ);
                  pr_c(p, ')');
               }
               else
                  pr_s(p, "0.0f");
            }
         pr_c(p, ')');
         return;
      }
      if (t->kind == RSLC_TY_MAT && at->kind == RSLC_TY_MAT)
      {
         /* columns kept, the rest from the identity */
         unsigned r, cc;
         pr_type(p, t);
         pr_c(p, '(');
         for (cc = 0; cc < t->cols; cc++)
            for (r = 0; r < t->rows; r++)
            {
               if (cc || r)
                  pr_s(p, ", ");
               if (cc < at->cols && r < at->rows)
               {
                  pr_c(p, '(');
                  pr_expr(p, an, PR_PREC_SEQ);
                  pr_s(p, ")[");
                  pr_u(p, cc);
                  pr_s(p, "][");
                  pr_u(p, r);
                  pr_c(p, ']');
               }
               else
                  pr_s(p, cc == r ? "1.0f" : "0.0f");
            }
         pr_c(p, ')');
         return;
      }
      if (t->kind == RSLC_TY_VEC && at->kind == RSLC_TY_MAT)
      {
         rslc_err(p->c, "hlsl: vector from a matrix", NULL, n->line);
         p->ok = false;
         return;
      }
   }
   pr_type(p, t);
   pr_c(p, '(');
   for (i = 0; i < cnt; i++)
   {
      uint32_t an = rslc_list_item(p->c, n->b, i);
      const struct rslc_node *a = rslc_node_at(p->c, an);
      unsigned ac = rslc_ty_components(a->type);
      struct rslc_cval cv;
      if (have >= need)
         break;   /* GLSL ignores arguments past the last component */
      if (i)
         pr_s(p, ", ");
      if (have + ac > need && a->type->kind == RSLC_TY_VEC)
      {
         /* a partly used vector: its leading components */
         unsigned k, keep = need - have;
         pr_c(p, '(');
         pr_expr(p, an, PR_PREC_SEQ);
         pr_s(p, ").");
         for (k = 0; k < keep; k++)
            pr_c(p, comps[k]);
         have = need;
         continue;
      }
      have += ac;
      if (a->op == RSLC_OP_CONST && a->type->kind == RSLC_TY_SCALAR
            && a->type->base != t->base && rslc_const_eval(p->c, an, &cv))
      {
         /* a literal of another base converts here */
         struct rslc_cval cc;
         const struct rslc_type *st = rslc_type_basic(p->c, RSLC_TY_SCALAR,
               (enum rslc_base)t->base, 1, 1);
         double d = a->type->base == RSLC_BASE_FLOAT ? cv.d[0]
            : a->type->base == RSLC_BASE_INT ? (double)(int32_t)cv.v[0] : (double)cv.v[0];
         memset(&cc, 0, sizeof(cc));
         cc.type = st;
         if (t->base == RSLC_BASE_FLOAT)
         {
            float f = (float)d;
            memcpy(&cc.v[0], &f, sizeof(f));
         }
         else if (t->base == RSLC_BASE_BOOL)
            cc.v[0] = d != 0.0;
         else if (a->type->base == RSLC_BASE_FLOAT)
            cc.v[0] = t->base == RSLC_BASE_INT ? (uint32_t)(int32_t)d : (uint32_t)d;
         else
            cc.v[0] = cv.v[0];
         pr_cval(p, st, &cc);
      }
      else
         pr_expr(p, an, PR_PREC_ASSIGN);
   }
   pr_c(p, ')');
}

/* MSL: a constructor.  Vectors and matrices construct as in GLSL but
 * for a vector from a longer one (a swizzle) and a matrix from another
 * (spelled by columns); an aggregate is a braced temporary. */
static void pr_msl_construct(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   const struct rslc_type *t = n->type;
   uint32_t cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
   uint32_t i;
   static const char comps[] = "xyzw";

   if (pr_is_aggregate(t))
   {
      pr_type(p, t);
      pr_initlist(p, node);
      return;
   }
   if (cnt == 1)
   {
      uint32_t an = rslc_list_item(p->c, n->b, 0);
      const struct rslc_type *at = rslc_node_at(p->c, an)->type;
      if ((t->kind == RSLC_TY_VEC || t->kind == RSLC_TY_SCALAR) && at->kind == RSLC_TY_VEC
            && at->rows > (t->kind == RSLC_TY_VEC ? t->rows : 1))
      {
         unsigned keep = t->kind == RSLC_TY_VEC ? t->rows : 1;
         if (at->base != t->base)
         {
            pr_type(p, t);
            pr_c(p, '(');
         }
         pr_c(p, '(');
         pr_expr(p, an, PR_PREC_SEQ);
         pr_s(p, ").");
         for (i = 0; i < keep; i++)
            pr_c(p, comps[i]);
         if (at->base != t->base)
            pr_c(p, ')');
         return;
      }
      if (t->kind == RSLC_TY_MAT && at->kind == RSLC_TY_MAT)
      {
         unsigned r, cc;
         pr_type(p, t);
         pr_c(p, '(');
         for (cc = 0; cc < t->cols; cc++)
         {
            if (cc)
               pr_s(p, ", ");
            if (cc < at->cols)
            {
               if (at->rows == t->rows)
               {
                  pr_c(p, '(');
                  pr_expr(p, an, PR_PREC_SEQ);
                  pr_s(p, ")[");
                  pr_u(p, cc);
                  pr_c(p, ']');
                  continue;
               }
               pr_type(p, rslc_type_basic(p->c, RSLC_TY_VEC, RSLC_BASE_FLOAT, t->rows, 1));
               pr_s(p, "((");
               pr_expr(p, an, PR_PREC_SEQ);
               pr_s(p, ")[");
               pr_u(p, cc);
               pr_c(p, ']');
               if (at->rows > t->rows)
               {
                  pr_c(p, '.');
                  for (r = 0; r < t->rows; r++)
                     pr_c(p, comps[r]);
               }
               else
                  for (r = at->rows; r < t->rows; r++)
                     pr_s(p, r == cc ? ", 1.0" : ", 0.0");
               pr_c(p, ')');
            }
            else
            {
               pr_type(p, rslc_type_basic(p->c, RSLC_TY_VEC, RSLC_BASE_FLOAT, t->rows, 1));
               pr_c(p, '(');
               for (r = 0; r < t->rows; r++)
               {
                  if (r)
                     pr_s(p, ", ");
                  pr_s(p, r == cc ? "1.0" : "0.0");
               }
               pr_c(p, ')');
            }
         }
         pr_c(p, ')');
         return;
      }
      if (t->kind == RSLC_TY_VEC && at->kind == RSLC_TY_MAT)
      {
         rslc_err(p->c, "msl: vector from a matrix", NULL, n->line);
         p->ok = false;
         return;
      }
   }
   pr_type(p, t);
   pr_c(p, '(');
   if (t->kind == RSLC_TY_VEC || t->kind == RSLC_TY_MAT)
   {
      /* GLSL lets the last argument run past the components and a
       * matrix take scalars and vectors mixed; Metal takes neither, so
       * the components are spelled out where the arguments are not
       * whole columns, and what runs past is left off */
      unsigned want = t->kind == RSLC_TY_VEC ? t->rows : (unsigned)t->rows * t->cols;
      unsigned have = 0, k;
      bool     split = false;
      for (i = 0; i < cnt; i++)
      {
         const struct rslc_type *at = rslc_node_at(p->c, rslc_list_item(p->c, n->b, i))->type;
         unsigned c = at->kind == RSLC_TY_VEC ? at->rows : 1;
         if (t->kind == RSLC_TY_MAT && !(cnt == t->cols && at->kind == RSLC_TY_VEC
                  && at->rows == t->rows))
            split = split || at->kind == RSLC_TY_VEC;
         have += c;
      }
      if (have > want || split)
      {
         unsigned out = 0;
         for (i = 0; i < cnt && out < want; i++)
         {
            uint32_t an = rslc_list_item(p->c, n->b, i);
            const struct rslc_type *at = rslc_node_at(p->c, an)->type;
            unsigned c = at->kind == RSLC_TY_VEC ? at->rows : 1;
            if (out)
               pr_s(p, ", ");
            if (c == 1)
            {
               pr_expr(p, an, PR_PREC_ASSIGN);
               out++;
               continue;
            }
            if (!split)
            {
               /* the vector whole, or the part of it that fits */
               unsigned use = c < want - out ? c : want - out;
               if (use == c)
                  pr_expr(p, an, PR_PREC_ASSIGN);
               else
               {
                  pr_c(p, '(');
                  pr_expr(p, an, PR_PREC_SEQ);
                  pr_s(p, ").");
                  for (k = 0; k < use; k++)
                     pr_c(p, comps[k]);
               }
               out += use;
               continue;
            }
            for (k = 0; k < c && out < want; k++, out++)
            {
               if (k)
                  pr_s(p, ", ");
               pr_c(p, '(');
               pr_expr(p, an, PR_PREC_SEQ);
               pr_s(p, ").");
               pr_c(p, comps[k]);
            }
         }
         pr_c(p, ')');
         return;
      }
   }
   for (i = 0; i < cnt; i++)
   {
      if (i)
         pr_s(p, ", ");
      pr_expr(p, rslc_list_item(p->c, n->b, i), PR_PREC_ASSIGN);
   }
   pr_c(p, ')');
}

#ifdef RSLC_EXTENDED
/* MSL: workgroup memory as a C array, as SPIRV-Cross declares it, or a
 * reference to one (@ref): T name[N][M] / T (&name)[N][M]. */
static void pr_msl_shared_decl(struct rslc_pr *p, const struct rslc_var *v, bool ref)
{
   const struct rslc_type *t = v->type;
   while (t->kind == RSLC_TY_ARRAY)
      t = t->elem;
   pr_type(p, t);
   pr_c(p, ' ');
   if (ref)
      pr_s(p, v->type->kind == RSLC_TY_ARRAY ? "(&" : "&");
   pr_var_name(p, v);
   if (ref && v->type->kind == RSLC_TY_ARRAY)
      pr_c(p, ')');
   for (t = v->type; t->kind == RSLC_TY_ARRAY; t = t->elem)
   {
      pr_c(p, '[');
      pr_u(p, t->array_len);
      pr_c(p, ']');
   }
}
#endif

/* MSL: the environment a function takes as parameters, declared
 * (@decl) or passed. */
static void pr_msl_env(struct rslc_pr *p, const struct rslc_func *f, bool decl, bool *first)
{
   const struct rslc_prog *pr = &p->c->prog;
   const uint8_t *env = p->fenv + f->id * p->envn;
   uint32_t i;
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!env[i])
         continue;
      if (!*first)
         pr_s(p, ", ");
      *first = false;
      if (v->storage == RSLC_ST_SAMPLER)
      {
#ifdef RSLC_EXTENDED
         /* an array of samplers by reference, as SPIRV-Cross takes it;
          * a buffer or multisampled image has no sampler state */
         if (v->type->kind == RSLC_TY_ARRAY)
         {
            if (decl)
            {
               pr_s(p, "thread const array<");
               pr_type(p, v->type->elem);
               pr_s(p, ", ");
               pr_u(p, v->type->array_len);
               pr_s(p, ">& ");
            }
            pr_var_name(p, v);
            pr_s(p, ", ");
            if (decl)
            {
               pr_s(p, "thread const array<sampler, ");
               pr_u(p, v->type->array_len);
               pr_s(p, ">& ");
            }
            pr_var_name(p, v);
            pr_s(p, "Smplr");
            continue;
         }
         if (v->type->kind == RSLC_TY_SAMPLERBUFFER || v->type->kind == RSLC_TY_SAMPLER2DMSARRAY)
         {
            if (decl)
            {
               pr_type(p, v->type);
               pr_c(p, ' ');
            }
            pr_var_name(p, v);
            continue;
         }
#endif
         if (decl)
         {
            pr_type(p, v->type);
            pr_c(p, ' ');
         }
         pr_var_name(p, v);
         pr_s(p, ", ");
         if (decl)
            pr_s(p, "sampler ");
         pr_var_name(p, v);
         pr_s(p, "Smplr");
         continue;
      }
#ifdef RSLC_EXTENDED
      if (v->storage == RSLC_ST_IMAGE || v->storage == RSLC_ST_SUBPASS)
      {
         if (decl)
         {
            pr_type(p, v->type);
            pr_c(p, ' ');
         }
         pr_var_name(p, v);
         continue;
      }
      if (v->storage == RSLC_ST_SHARED)
      {
         if (decl)
         {
            pr_s(p, "threadgroup ");
            pr_msl_shared_decl(p, v, true);
            continue;
         }
         pr_var_name(p, v);
         continue;
      }
#endif
      if (decl)
      {
         pr_s(p, "thread ");
         pr_type(p, v->type);
         pr_s(p, "& ");
      }
      pr_var_name(p, v);
   }
   for (i = 0; i < RSLC_MAX_BLOCKS; i++)
   {
      const struct rslc_blockdecl *b = &pr->blocks[i];
      if (!env[pr->nvars + i])
         continue;
      if (!*first)
         pr_s(p, ", ");
      *first = false;
      if (decl)
      {
#ifdef RSLC_EXTENDED
         (void)b;
         pr_msl_block_ref(p, i);
#else
         pr_s(p, "constant ");
         pr_s(p, b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO"));
         pr_s(p, "& ");
#endif
      }
      pr_s(p, pr_msl_instance(p, i));
   }
}

/* MSL: environment parameters a local or parameter of the function
 * would shadow are renamed for the function's duration. */
static void pr_msl_shadow(struct rslc_pr *p, const struct rslc_func *f, const struct rslc_sym *name)
{
   const struct rslc_prog *pr = &p->c->prog;
   const uint8_t *env = p->fenv + f->id * p->envn;
   uint32_t i;
   if (!name)
      return;
   for (i = 1; i < pr->nvars; i++)
      if (env[i] && pr->vars[i]->name == name)
         p->renamed[i] = 1;
}

static void pr_msl_rename_walk(struct rslc_pr *p, const struct rslc_func *f, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node)
      return;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_DECL:
         pr_msl_shadow(p, f, p->c->prog.vars[n->a]->name);
         return;
      case RSLC_OP_BLOCK:
      case RSLC_OP_SWITCH:
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            pr_msl_rename_walk(p, f, rslc_list_item(p->c, n->b, i));
         return;
      case RSLC_OP_FOR:
         pr_msl_rename_walk(p, f, rslc_list_item(p->c, n->b, 0));
         pr_msl_rename_walk(p, f, rslc_list_item(p->c, n->b, 3));
         return;
      case RSLC_OP_IF:
         pr_msl_rename_walk(p, f, n->b);
         pr_msl_rename_walk(p, f, n->c);
         return;
      case RSLC_OP_WHILE:
         pr_msl_rename_walk(p, f, n->b);
         return;
      case RSLC_OP_DO:
         pr_msl_rename_walk(p, f, n->a);
         return;
      default:
         return;
   }
}

static void pr_msl_rename(struct rslc_pr *p, const struct rslc_func *f)
{
   uint32_t i;
   memset(p->renamed, 0, p->c->prog.nvars + 1);
   if (!f)
      return;
   for (i = 0; i < f->nparams; i++)
      pr_msl_shadow(p, f, f->params[i]->name);
   pr_msl_rename_walk(p, f, f->body);
}

/* The environment of each reachable function, to a fixed point over
 * the calls. */
static void pr_msl_env_mark(struct rslc_pr *p, uint8_t *env, uint32_t node, bool *changed)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node)
      return;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
         return;
      case RSLC_OP_VAR:
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         uint32_t slot;
         switch (v->storage)
         {
            case RSLC_ST_IN: case RSLC_ST_OUT: case RSLC_ST_BUILTIN:
            case RSLC_ST_GLOBAL: case RSLC_ST_SAMPLER:
#ifdef RSLC_EXTENDED
            case RSLC_ST_IMAGE: case RSLC_ST_SHARED: case RSLC_ST_SUBPASS:
               /* a call, not a value handed down */
               if (v->builtin == RSLC_BI_HELPERINVOCATION)
                  return;
#endif
               slot = n->a;
               break;
            case RSLC_ST_BLOCK: case RSLC_ST_MEMBER:
               slot = p->c->prog.nvars + v->block;
               break;
            default:
               return;
         }
         if (!env[slot])
         {
            env[slot] = 1;
            *changed  = true;
         }
         return;
      }
      case RSLC_OP_DECL:
         pr_msl_env_mark(p, env, p->c->prog.vars[n->a]->init, changed);
         return;
      case RSLC_OP_CALL:
      {
         /* the callee's environment is the caller's too */
         const uint8_t *callee = p->fenv + p->c->prog.funcs[n->a]->id * p->envn;
         for (i = 1; i < p->envn; i++)
            if (callee[i] && !env[i])
            {
               env[i]   = 1;
               *changed = true;
            }
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            pr_msl_env_mark(p, env, rslc_list_item(p->c, n->b, i), changed);
         return;
      }
      case RSLC_OP_MEMBER: case RSLC_OP_SWIZZLE: case RSLC_OP_CONVERT:
      case RSLC_OP_EXPR: case RSLC_OP_RETURN: case RSLC_OP_CASE:
         pr_msl_env_mark(p, env, n->a, changed);
         return;
      case RSLC_OP_BUILTIN: case RSLC_OP_CONSTRUCT: case RSLC_OP_BLOCK:
      case RSLC_OP_FOR: case RSLC_OP_SWITCH:
         if (n->op == RSLC_OP_SWITCH)
            pr_msl_env_mark(p, env, n->a, changed);
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            pr_msl_env_mark(p, env, rslc_list_item(p->c, n->b, i), changed);
         return;
      default:
         pr_msl_env_mark(p, env, n->a, changed);
         pr_msl_env_mark(p, env, n->b, changed);
         pr_msl_env_mark(p, env, n->c, changed);
         return;
   }
}

static bool pr_msl_env_build(struct rslc_pr *p)
{
   const struct rslc_prog *pr = &p->c->prog;
   bool changed = true;
   uint32_t i;
   p->envn = pr->nvars + RSLC_MAX_BLOCKS;
   p->fenv = (uint8_t*)rslc_arena_zalloc(p->c, (size_t)p->envn * (pr->nfuncs + 1));
   if (!p->fenv)
      return false;
   while (changed)
   {
      changed = false;
      for (i = 1; i < pr->nfuncs; i++)
         if (p->reach[i] && pr->funcs[i]->body)
            pr_msl_env_mark(p, p->fenv + pr->funcs[i]->id * p->envn, pr->funcs[i]->body, &changed);
   }
   /* main0 initialises the globals rslc_main reaches, so whatever
    * their initialisers name is in its scope too */
   changed = true;
   while (changed)
   {
      uint8_t *menv = p->fenv + pr->main_fn->id * p->envn;
      changed = false;
      for (i = 1; i < pr->nvars; i++)
         if (menv[i] && pr->vars[i]->storage == RSLC_ST_GLOBAL && pr->vars[i]->init)
            pr_msl_env_mark(p, menv, pr->vars[i]->init, &changed);
   }
   return true;
}

/* M / s printed as M * (1.0 / s): what glslang's module computes. */
static void pr_mat_div_scalar(struct rslc_pr *p, uint32_t m, uint32_t s, int ctx)
{
   int prec = PR_PREC_MUL;
   if (prec > ctx)
      pr_c(p, '(');
   pr_expr(p, m, prec);
   pr_s(p, p->hlsl || p->msl ? " * (1.0f / " : " * (1.0 / ");
   pr_expr(p, s, PR_PREC_MUL);
   pr_c(p, ')');
   if (prec > ctx)
      pr_c(p, ')');
}

#ifdef RSLC_EXTENDED
/* ---- HLSL storage buffers ----
 * A storage block becomes a (RW)ByteAddressBuffer named after the
 * block, at t<binding> read only and u<binding> otherwise, as SPIRV-Cross
 * lays it out: reads Load at the member's byte offset, a struct element
 * through a loader made for it, atomics through Interlocked helpers. */

/* The block (uniform or storage) an access is rooted in, or -1. */
static int pr_block_root(struct rslc_pr *p, uint32_t node)
{
   for (;;)
   {
      const struct rslc_node *n = rslc_node_at(p->c, node);
      if (n->op == RSLC_OP_INDEX || n->op == RSLC_OP_MEMBER)
      {
         node = n->a;
         continue;
      }
      if (n->op == RSLC_OP_VAR)
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         if (v->storage == RSLC_ST_MEMBER || v->storage == RSLC_ST_BLOCK)
            return (int)v->block;
      }
      return -1;
   }
}

/* The storage block an access is rooted in, or -1. */
static int pr_hlsl_buffer_root(struct rslc_pr *p, uint32_t node)
{
   for (;;)
   {
      const struct rslc_node *n = rslc_node_at(p->c, node);
      if (n->op == RSLC_OP_INDEX || n->op == RSLC_OP_MEMBER)
      {
         node = n->a;
         continue;
      }
      if (n->op == RSLC_OP_VAR)
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         if ((v->storage == RSLC_ST_MEMBER || v->storage == RSLC_ST_BLOCK)
               && p->c->prog.blocks[v->block].buffer)
            return (int)v->block;
      }
      return -1;
   }
}

static void pr_hlsl_buffer_name(struct rslc_pr *p, unsigned block)
{
   pr_ident(p, p->c->prog.blocks[block].type->name);
}

/* The byte offset of an access into a storage block, as an expression. */
static void pr_hlsl_buffer_offset(struct rslc_pr *p, uint32_t node, bool std140)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   if (n->op == RSLC_OP_VAR)
   {
      const struct rslc_var *v = p->c->prog.vars[n->a];
      if (v->storage == RSLC_ST_MEMBER)
         pr_u(p, rslc_layout_field_offset(p->c->prog.blocks[v->block].type, v->member, std140));
      else
         pr_c(p, '0');
      return;
   }
   if (n->op == RSLC_OP_MEMBER)
   {
      const struct rslc_node *base = rslc_node_at(p->c, n->a);
      uint32_t off = rslc_layout_field_offset(base->type, n->b, std140);
      if (base->op == RSLC_OP_VAR)
      {
         pr_u(p, off);
         return;
      }
      pr_c(p, '(');
      pr_hlsl_buffer_offset(p, n->a, std140);
      pr_s(p, " + ");
      pr_u(p, off);
      pr_c(p, ')');
      return;
   }
   {
      /* an element: its index times the stride, a vector's at four */
      const struct rslc_node *base = rslc_node_at(p->c, n->a);
      uint32_t a, s, st;
      if (base->type->kind == RSLC_TY_VEC)
         st = 4;
      else
         rslc_layout_of_type(base->type, std140, &a, &s, &st);
      pr_c(p, '(');
      pr_hlsl_buffer_offset(p, n->a, std140);
      pr_s(p, " + uint(");
      pr_expr(p, n->b, PR_PREC_ASSIGN);
      pr_s(p, ") * ");
      pr_u(p, st);
      pr_c(p, ')');
   }
}

/* Reads a scalar or vector of a storage block at a byte offset the
 * caller prints between the parentheses. */
static bool pr_hlsl_buffer_load_head(struct rslc_pr *p, unsigned block, const struct rslc_type *t)
{
   unsigned n = t->kind == RSLC_TY_VEC ? t->rows : 1;
   if ((t->kind != RSLC_TY_SCALAR && t->kind != RSLC_TY_VEC) || t->base == RSLC_BASE_BOOL)
   {
      rslc_err(p->c, "hlsl: a storage buffer member that is not a number or vector", NULL, 0);
      p->ok = false;
      return false;
   }
   if (t->base == RSLC_BASE_FLOAT)
      pr_s(p, "asfloat(");
   else if (t->base == RSLC_BASE_INT)
      pr_s(p, "asint(");
   else
      pr_c(p, '(');
   pr_hlsl_buffer_name(p, block);
   pr_s(p, ".Load");
   if (n > 1)
      pr_u(p, n);
   pr_c(p, '(');
   return true;
}

/* A read of a storage block: a number or vector loads, a struct goes
 * through its loader. */
static void pr_hlsl_buffer_read(struct rslc_pr *p, unsigned block, uint32_t node)
{
   const struct rslc_type *t  = rslc_node_at(p->c, node)->type;
   bool std140 = p->c->prog.blocks[block].std140;
   if (t->kind == RSLC_TY_STRUCT)
   {
      pr_s(p, "rslc_load_");
      pr_hlsl_buffer_name(p, block);
      pr_c(p, '_');
      pr_ident(p, t->name);
      pr_c(p, '(');
      pr_hlsl_buffer_offset(p, node, std140);
      pr_c(p, ')');
      return;
   }
   if (!pr_hlsl_buffer_load_head(p, block, t))
      return;
   pr_hlsl_buffer_offset(p, node, std140);
   pr_s(p, "))");
}

/* The declaration, a loader for each struct its arrays hold, and the
 * atomics of a writable one. */
static void pr_hlsl_buffer_decl(struct rslc_pr *p, unsigned block)
{
   static const char *const ops[7][2] = {
      { "atomicAdd", "InterlockedAdd" }, { "atomicMin", "InterlockedMin" },
      { "atomicMax", "InterlockedMax" }, { "atomicAnd", "InterlockedAnd" },
      { "atomicOr", "InterlockedOr" }, { "atomicXor", "InterlockedXor" },
      { "atomicExchange", "InterlockedExchange" } };
   static const char *const tys[2] = { "int", "uint" };
   const struct rslc_blockdecl *b = &p->c->prog.blocks[block];
   uint32_t i, k, f;
   pr_s(p, b->readonly ? "ByteAddressBuffer " : "RWByteAddressBuffer ");
   pr_hlsl_buffer_name(p, block);
   pr_s(p, b->readonly ? " : register(t" : " : register(u");
   pr_u(p, b->binding == RSLC_UNSET ? 0 : b->binding);
   pr_s(p, ");");
   pr_nl(p);
   for (i = 0; i < b->type->nfields; i++)
   {
      const struct rslc_type *st = b->type->fields[i].type;
      while (st->kind == RSLC_TY_ARRAY)
         st = st->elem;
      if (st->kind != RSLC_TY_STRUCT)
         continue;
      pr_ident(p, st->name);
      pr_s(p, " rslc_load_");
      pr_hlsl_buffer_name(p, block);
      pr_c(p, '_');
      pr_ident(p, st->name);
      pr_s(p, "(uint at)");
      pr_nl(p);
      pr_c(p, '{');
      p->indent++;
      pr_nl(p);
      pr_ident(p, st->name);
      pr_s(p, " r;");
      for (f = 0; f < st->nfields; f++)
      {
         pr_nl(p);
         pr_s(p, "r.");
         pr_ident(p, st->fields[f].name);
         pr_s(p, " = ");
         if (!pr_hlsl_buffer_load_head(p, block, st->fields[f].type))
            return;
         pr_s(p, "at + ");
         pr_u(p, rslc_layout_field_offset(st, f, b->std140));
         pr_s(p, "));");
      }
      pr_nl(p);
      pr_s(p, "return r;");
      p->indent--;
      pr_nl(p);
      pr_c(p, '}');
      pr_nl(p);
   }
   if (b->readonly)
      return;
   for (k = 0; k < 2; k++)
   {
      for (i = 0; i < 7; i++)
      {
         pr_s(p, tys[k]);
         pr_s(p, " rslc_");
         pr_hlsl_buffer_name(p, block);
         pr_c(p, '_');
         pr_s(p, ops[i][0]);
         pr_c(p, '_');
         pr_c(p, tys[k][0]);
         pr_s(p, "(uint o, ");
         pr_s(p, tys[k]);
         pr_s(p, " v) { ");
         pr_s(p, tys[k]);
         pr_s(p, " r; ");
         pr_hlsl_buffer_name(p, block);
         pr_c(p, '.');
         pr_s(p, ops[i][1]);
         pr_s(p, "(o, v, r); return r; }");
         pr_nl(p);
      }
      pr_s(p, tys[k]);
      pr_s(p, " rslc_");
      pr_hlsl_buffer_name(p, block);
      pr_s(p, "_atomicCompSwap_");
      pr_c(p, tys[k][0]);
      pr_s(p, "(uint o, ");
      pr_s(p, tys[k]);
      pr_s(p, " c, ");
      pr_s(p, tys[k]);
      pr_s(p, " v) { ");
      pr_s(p, tys[k]);
      pr_s(p, " r; ");
      pr_hlsl_buffer_name(p, block);
      pr_s(p, ".InterlockedCompareExchange(o, c, v, r); return r; }");
      pr_nl(p);
   }
}
#endif

/* An argument of a constructor of @bt or of an array of it: a literal of
 * another base converts here, as it did in the SPIR-V. */
static void pr_construct_arg(struct rslc_pr *p, uint32_t an, const struct rslc_type *bt)
{
   const struct rslc_node *a = rslc_node_at(p->c, an);
   struct rslc_cval cv;
   if (a->op == RSLC_OP_CONST && a->type->kind == RSLC_TY_SCALAR
         && bt->kind != RSLC_TY_STRUCT && a->type->base != bt->base
         && rslc_const_eval(p->c, an, &cv))
   {
      struct rslc_cval cc;
      const struct rslc_type *st = rslc_type_basic(p->c, RSLC_TY_SCALAR,
            (enum rslc_base)bt->base, 1, 1);
      double d = a->type->base == RSLC_BASE_FLOAT ? cv.d[0]
         : a->type->base == RSLC_BASE_INT ? (double)(int32_t)cv.v[0] : (double)cv.v[0];
      memset(&cc, 0, sizeof(cc));
      cc.type = st;
      if (bt->base == RSLC_BASE_FLOAT)
      {
         float f = (float)d;
         memcpy(&cc.v[0], &f, sizeof(f));
      }
      else if (bt->base == RSLC_BASE_BOOL)
         cc.v[0] = d != 0.0;
      else if (a->type->base == RSLC_BASE_FLOAT)
         cc.v[0] = bt->base == RSLC_BASE_INT ? (uint32_t)(int32_t)d : (uint32_t)d;
      else
         cc.v[0] = cv.v[0];
      pr_cval(p, st, &cc);
   }
   else
      pr_expr(p, an, PR_PREC_ASSIGN);
}

/* The elements of a nested array's constructor, in one list. */
static void pr_flat_items(struct rslc_pr *p, uint32_t node, bool *first)
{
   const struct rslc_node *n  = rslc_node_at(p->c, node);
   const struct rslc_type *bt = n->type->elem;
   uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
   for (i = 0; i < cnt; i++)
   {
      uint32_t an = rslc_list_item(p->c, n->b, i);
      if (bt->kind == RSLC_TY_ARRAY)
      {
         pr_flat_items(p, an, first);
         continue;
      }
      if (!*first)
         pr_s(p, ", ");
      *first = false;
      pr_construct_arg(p, an, bt);
   }
}

/* An index as an int: the sum below mixes none of its terms' types. */
static void pr_int_index(struct rslc_pr *p, uint32_t node, int ctx)
{
   struct rslc_cval cv;
   if (rslc_const_eval(p->c, node, &cv))
      pr_u(p, cv.v[0]);
   else if (rslc_node_at(p->c, node)->type->base == RSLC_BASE_INT)
      pr_expr(p, node, ctx);
   else
   {
      pr_s(p, "int(");
      pr_expr(p, node, PR_PREC_SEQ);
      pr_c(p, ')');
   }
}

/* The place of an element of a nested array in the single one. */
static void pr_flat_place(struct rslc_pr *p, uint32_t node, int ctx)
{
   const struct rslc_node *n    = rslc_node_at(p->c, node);
   const struct rslc_node *base = rslc_node_at(p->c, n->a);
   if (base->op != RSLC_OP_INDEX || base->type->kind != RSLC_TY_ARRAY)
   {
      pr_int_index(p, n->b, ctx);
      return;
   }
   if (ctx != PR_PREC_SEQ)
      pr_c(p, '(');
   pr_flat_place(p, n->a, PR_PREC_MUL);
   pr_s(p, " * ");
   pr_u(p, base->type->array_len);
   pr_s(p, " + ");
   pr_int_index(p, n->b, PR_PREC_ADD - 1);
   if (ctx != PR_PREC_SEQ)
      pr_c(p, ')');
}

static void pr_flat_index(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   uint32_t root = n->a;
   while (rslc_node_at(p->c, root)->op == RSLC_OP_INDEX && rslc_node_at(p->c, root)->type->kind == RSLC_TY_ARRAY)
      root = rslc_node_at(p->c, root)->a;
   pr_expr(p, root, PR_PREC_POSTFIX);
   pr_c(p, '[');
   pr_flat_place(p, node, PR_PREC_SEQ);
   pr_c(p, ']');
}

static void pr_expr(struct rslc_pr *p, uint32_t node, int ctx)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   struct rslc_cval cv;
   int prec;

   if (!p->ok)
      return;
   if (pr_fold(p, n, node, &cv))
   {
      bool neg = n->type->kind == RSLC_TY_SCALAR
         && ((n->type->base == RSLC_BASE_FLOAT && (cv.v[0] & 0x80000000u))
            || (n->type->base == RSLC_BASE_INT && (int32_t)cv.v[0] < 0));
      if (neg && ctx < PR_PREC_UNARY)
         pr_c(p, '(');
      pr_cval(p, n->type, &cv);
      if (neg && ctx < PR_PREC_UNARY)
         pr_c(p, ')');
      return;
   }

   if (p->msl_ginit && n->type && (n->type->kind == RSLC_TY_SCALAR
            || n->type->kind == RSLC_TY_VEC || n->type->kind == RSLC_TY_MAT)
         && rslc_const_eval(p->c, node, &cv))
   {
      /* a program-scope constant's value, whatever names it */
      pr_cval(p, n->type, &cv);
      return;
   }

   if (p->msl && p->nhoist && (n->op == RSLC_OP_SWIZZLE || n->op == RSLC_OP_INDEX))
   {
      uint32_t temp = pr_hoisted(p, node);
      if (temp != RSLC_UNSET)
      {
         pr_temp_name(p, temp);
         return;
      }
   }

#ifdef RSLC_EXTENDED
   /* MSL holds a block's bool as a uint: a read turns it back */
   if (p->msl && !p->msl_boolread && n->type && n->type->base == RSLC_BASE_BOOL
         && (n->type->kind == RSLC_TY_SCALAR || n->type->kind == RSLC_TY_VEC)
         && (n->op == RSLC_OP_VAR || n->op == RSLC_OP_INDEX || n->op == RSLC_OP_MEMBER)
         && pr_block_root(p, node) >= 0)
   {
      p->msl_boolread = true;
      pr_type(p, n->type);
      pr_c(p, '(');
      pr_expr(p, node, PR_PREC_SEQ);
      pr_c(p, ')');
      p->msl_boolread = false;
      return;
   }
   if (p->hlsl && (n->op == RSLC_OP_VAR || n->op == RSLC_OP_INDEX || n->op == RSLC_OP_MEMBER))
   {
      int blk = pr_hlsl_buffer_root(p, node);
      if (blk >= 0)
      {
         pr_hlsl_buffer_read(p, (unsigned)blk, node);
         return;
      }
   }
#endif
   switch (n->op)
   {
      case RSLC_OP_CONST:
         cv.type = n->type;
         cv.v[0] = n->a;
         pr_cval(p, n->type, &cv);
         break;
      case RSLC_OP_VAR:
         pr_var_name(p, p->c->prog.vars[n->a]);
         break;
      case RSLC_OP_MEMBER:
      {
         const struct rslc_node *base = rslc_node_at(p->c, n->a);
         if (p->hlsl && base->op == RSLC_OP_VAR
               && p->c->prog.vars[base->a]->storage == RSLC_ST_BLOCK)
         {
            pr_hlsl_member(p, p->c->prog.vars[base->a]->block, n->b);
            break;
         }
         if (p->names && p->names->flatten && base->op == RSLC_OP_VAR
               && p->c->prog.vars[base->a]->storage == RSLC_ST_BLOCK)
         {
            pr_flat_member(p, p->c->prog.vars[base->a]->block, n->b);
            break;
         }
         pr_expr(p, n->a, PR_PREC_POSTFIX);
         pr_c(p, '.');
         pr_ident(p, base->type->fields[n->b].name);
         break;
      }
      case RSLC_OP_INDEX:
      {
         const struct rslc_node *base = rslc_node_at(p->c, n->a);
         struct rslc_cval cv;
         /* a constant component of a vector prints as the swizzle, as
          * SPIRV-Cross prints it: Mesa compiles v[0] and v.x apart and
          * rounds the two differently */
         if (base->type->kind == RSLC_TY_VEC && rslc_const_eval(p->c, n->b, &cv) && cv.v[0] < 4)
         {
            pr_expr(p, n->a, PR_PREC_POSTFIX);
            pr_c(p, '.');
            pr_c(p, "xyzw"[cv.v[0]]);
            break;
         }
         if (     p->flat_arrays && base->op == RSLC_OP_INDEX && base->type->kind == RSLC_TY_ARRAY
               && PR_IS_NESTED(rslc_node_at(p->c, base->a)->type))
         {
            pr_flat_index(p, node);
            break;
         }
         pr_expr(p, n->a, PR_PREC_POSTFIX);
         pr_c(p, '[');
         pr_expr(p, n->b, PR_PREC_SEQ);
         pr_c(p, ']');
         break;
      }
      case RSLC_OP_SWIZZLE:
      {
         static const char comps[] = "xyzw";
         unsigned cnt = n->aux & 3u, i;
         const struct rslc_node *base = rslc_node_at(p->c, n->a);
         if (!cnt)
            cnt = 4;
         if (base->type->kind == RSLC_TY_SCALAR)
         {
            /* a scalar swizzle (x.xxx) needs GLSL 4.20: a splat does */
            if (cnt == 1)
               pr_expr(p, n->a, ctx);
            else if (p->hlsl)
            {
               pr_c(p, '(');
               pr_expr(p, n->a, PR_PREC_SEQ);
               pr_s(p, ").");
               pr_s(p, &"xxxx"[4 - cnt]);
            }
            else
            {
               pr_type(p, n->type);
               pr_c(p, '(');
               pr_expr(p, n->a, PR_PREC_SEQ);
               pr_c(p, ')');
            }
            break;
         }
         pr_expr(p, n->a, PR_PREC_POSTFIX);
         pr_c(p, '.');
         for (i = 0; i < cnt; i++)
            pr_c(p, comps[(n->aux >> (2 + 2 * i)) & 3u]);
         break;
      }
      case RSLC_OP_CALL:
         pr_ident(p, p->c->prog.funcs[n->a]->name);
         if (p->msl)
         {
            /* the arguments, then the environment the callee needs */
            const struct rslc_func *f = p->c->prog.funcs[n->a];
            uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
            bool first = cnt == 0;
            pr_c(p, '(');
            for (i = 0; i < cnt; i++)
            {
               uint32_t a = rslc_list_item(p->c, n->b, i);
               if (i)
                  pr_s(p, ", ");
               if (RSLC_TY_IS_SAMPLER(rslc_node_at(p->c, a)->type->kind))
               {
                  pr_hl_tex(p, a, false);
                  pr_s(p, ", ");
                  pr_hl_tex(p, a, true);
               }
               else
                  pr_expr(p, a, PR_PREC_ASSIGN);
            }
            pr_msl_env(p, f, false, &first);
            pr_c(p, ')');
            break;
         }
         pr_args(p, n->b);
         break;
      case RSLC_OP_BUILTIN:
         pr_builtin(p, n);
         break;
      case RSLC_OP_CONSTRUCT:
      {
         /* a literal of another base converts here, as it did in the
          * SPIR-V: vec4(x, 0, 1) carries 0.0 and 1.0 */
         uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         const struct rslc_type *bt = n->type;
         while (bt->kind == RSLC_TY_ARRAY)
            bt = bt->elem;
         if (p->msl)
         {
            pr_msl_construct(p, node);
            break;
         }
         if (p->hlsl)
         {
            if (pr_is_aggregate(n->type))
            {
               /* hoisted into a temporary by the statement */
               uint32_t temp = pr_hoisted(p, node);
               if (temp == RSLC_UNSET)
               {
                  rslc_err(p->c, "hlsl: aggregate constructor here", NULL, n->line);
                  p->ok = false;
                  break;
               }
               pr_temp_name(p, temp);
               break;
            }
            pr_hlsl_construct(p, n);
            break;
         }
         pr_type_full(p, n->type);
         pr_c(p, '(');
         if (p->flat_arrays && PR_IS_NESTED(n->type))
         {
            bool first = true;
            pr_flat_items(p, node, &first);
            pr_c(p, ')');
            break;
         }
         for (i = 0; i < cnt; i++)
         {
            if (i)
               pr_s(p, ", ");
            pr_construct_arg(p, rslc_list_item(p->c, n->b, i), bt);
         }
         pr_c(p, ')');
         break;
      }
      case RSLC_OP_CONVERT:
         if (p->hlsl && pr_hlsl_to_bool(p, n->type, n->a))
            break;
         pr_type_full(p, n->type);
         pr_c(p, '(');
         pr_expr(p, n->a, PR_PREC_SEQ);
         pr_c(p, ')');
         break;
      case RSLC_OP_UNARY:
      {
         bool post = n->aux == RSLC_UN_POSTINC || n->aux == RSLC_UN_POSTDEC;
         int  need = post ? PR_PREC_POSTFIX : PR_PREC_UNARY;
         if (need > ctx)
            pr_c(p, '(');
         if (!post)
            pr_s(p, n->aux == RSLC_UN_NEG ? "-" : n->aux == RSLC_UN_NOT ? "!"
                  : n->aux == RSLC_UN_BITNOT ? "~" : n->aux == RSLC_UN_PREINC ? "++" : "--");
         pr_expr(p, n->a, need);
         if (post)
            pr_s(p, n->aux == RSLC_UN_POSTINC ? "++" : "--");
         if (need > ctx)
            pr_c(p, ')');
         break;
      }
      case RSLC_OP_BINARY:
      {
         const char *op = pr_binop_str(n->aux, &prec);
         if (n->aux == RSLC_BIN_DIV && rslc_node_at(p->c, n->a)->type->kind == RSLC_TY_MAT
               && rslc_node_at(p->c, n->b)->type->kind == RSLC_TY_SCALAR)
         {
            /* a matrix over a scalar is the matrix times the reciprocal,
             * as the SPIR-V emitter and glslang lower it */
            pr_mat_div_scalar(p, n->a, n->b, ctx);
            break;
         }
         if (p->hlsl || p->msl)
         {
            const struct rslc_type *ta = rslc_node_at(p->c, n->a)->type;
            const struct rslc_type *tb = rslc_node_at(p->c, n->b)->type;
            if (p->hlsl && n->aux == RSLC_BIN_MUL && (ta->kind == RSLC_TY_MAT || tb->kind == RSLC_TY_MAT)
                  && ta->kind != RSLC_TY_SCALAR && tb->kind != RSLC_TY_SCALAR)
            {
               /* a linear-algebra product: with matrices transposed
                * in this spelling, A * B is mul(B, A) */
               pr_s(p, "mul(");
               pr_expr(p, n->b, PR_PREC_ASSIGN);
               pr_s(p, ", ");
               pr_expr(p, n->a, PR_PREC_ASSIGN);
               pr_c(p, ')');
               break;
            }
            if ((n->aux == RSLC_BIN_EQ || n->aux == RSLC_BIN_NE) && ta->kind != RSLC_TY_SCALAR)
            {
               /* HLSL compares componentwise; GLSL asks for the whole */
               if (pr_is_aggregate(ta))
               {
                  rslc_err(p->c, "aggregate comparison", NULL, n->line);
                  p->ok = false;
                  break;
               }
               if (p->msl && ta->kind == RSLC_TY_MAT)
               {
                  /* column by column: Metal matrices have no comparison */
                  unsigned cc;
                  pr_c(p, '(');
                  for (cc = 0; cc < ta->cols; cc++)
                  {
                     if (cc)
                        pr_s(p, n->aux == RSLC_BIN_EQ ? " && " : " || ");
                     pr_s(p, n->aux == RSLC_BIN_EQ ? "all(" : "any(");
                     pr_expr(p, n->a, PR_PREC_POSTFIX);
                     pr_c(p, '[');
                     pr_u(p, cc);
                     pr_s(p, "] ");
                     pr_s(p, op);
                     pr_c(p, ' ');
                     pr_expr(p, n->b, PR_PREC_POSTFIX);
                     pr_c(p, '[');
                     pr_u(p, cc);
                     pr_s(p, "])");
                  }
                  pr_c(p, ')');
                  break;
               }
               pr_s(p, n->aux == RSLC_BIN_EQ ? "all(" : "any(");
               pr_expr(p, n->a, prec);
               pr_c(p, ' ');
               pr_s(p, op);
               pr_c(p, ' ');
               pr_expr(p, n->b, prec - 1);
               pr_c(p, ')');
               break;
            }
            if (n->aux == RSLC_BIN_XOR)
            {
               op   = "!=";
               prec = PR_PREC_EQ;
            }
         }
         if (prec > ctx)
            pr_c(p, '(');
         pr_expr(p, n->a, prec);
         pr_c(p, ' ');
         pr_s(p, op);
         pr_c(p, ' ');
         pr_expr(p, n->b, prec - 1);
         if (prec > ctx)
            pr_c(p, ')');
         break;
      }
      case RSLC_OP_ASSIGN:
#ifdef RSLC_EXTENDED
         if (p->hlsl && pr_hlsl_buffer_root(p, n->a) >= 0)
         {
            rslc_err(p->c, "hlsl: a store to a storage buffer; only its atomics write", NULL, n->line);
            p->ok = false;
            return;
         }
#endif
         if (PR_PREC_ASSIGN > ctx)
            pr_c(p, '(');
         pr_expr(p, n->a, PR_PREC_UNARY);
         pr_c(p, ' ');
         if (p->msl && n->aux == RSLC_BIN_MUL
               && (rslc_node_at(p->c, n->b)->type->kind == RSLC_TY_MAT
                  || n->type->kind == RSLC_TY_MAT))
         {
            /* Metal has no *= with a matrix operand: x = x * M */
            pr_s(p, "= ");
            pr_expr(p, n->a, PR_PREC_MUL);
            pr_s(p, " * ");
            pr_expr(p, n->b, PR_PREC_MUL);
            if (PR_PREC_ASSIGN > ctx)
               pr_c(p, ')');
            break;
         }
         if (p->hlsl && n->aux == RSLC_BIN_MUL
               && rslc_node_at(p->c, n->b)->type->kind == RSLC_TY_MAT)
         {
            /* x *= M is x = M-product, swapped as above */
            pr_s(p, "= mul(");
            pr_expr(p, n->b, PR_PREC_ASSIGN);
            pr_s(p, ", ");
            pr_expr(p, n->a, PR_PREC_ASSIGN);
            pr_c(p, ')');
            if (PR_PREC_ASSIGN > ctx)
               pr_c(p, ')');
            break;
         }
         if (n->aux == RSLC_BIN_DIV && n->type->kind == RSLC_TY_MAT
               && rslc_node_at(p->c, n->b)->type->kind == RSLC_TY_SCALAR)
         {
            pr_s(p, "= ");
            pr_mat_div_scalar(p, n->a, n->b, PR_PREC_ASSIGN);
            if (PR_PREC_ASSIGN > ctx)
               pr_c(p, ')');
            break;
         }
         if (n->aux != RSLC_BIN_NONE)
            pr_s(p, pr_binop_str(n->aux, &prec));
         pr_s(p, "= ");
         pr_expr(p, n->b, PR_PREC_ASSIGN);
         if (PR_PREC_ASSIGN > ctx)
            pr_c(p, ')');
         break;
      case RSLC_OP_TERNARY:
         if (p->hlsl && n->type->kind == RSLC_TY_STRUCT)
         {
            /* HLSL's ?: is for numbers */
            pr_s(p, "rslc_select(");
            pr_expr(p, n->a, PR_PREC_ASSIGN);
            pr_s(p, ", ");
            pr_expr(p, n->b, PR_PREC_ASSIGN);
            pr_s(p, ", ");
            pr_expr(p, n->c, PR_PREC_ASSIGN);
            pr_c(p, ')');
            break;
         }
         if (PR_PREC_COND > ctx)
            pr_c(p, '(');
         pr_expr(p, n->a, PR_PREC_COND - 1);
         pr_s(p, " ? ");
         pr_expr(p, n->b, PR_PREC_ASSIGN);
         pr_s(p, " : ");
         pr_expr(p, n->c, PR_PREC_ASSIGN);
         if (PR_PREC_COND > ctx)
            pr_c(p, ')');
         break;
      case RSLC_OP_SEQ:
         if (PR_PREC_SEQ > ctx)
            pr_c(p, '(');
         pr_expr(p, n->a, PR_PREC_SEQ);
         pr_s(p, ", ");
         pr_expr(p, n->b, PR_PREC_SEQ - 1);
         if (PR_PREC_SEQ > ctx)
            pr_c(p, ')');
         break;
      default:
         rslc_err(p->c, "glsl: unsupported expression", NULL, n->line);
         p->ok = false;
         break;
   }
}

/* ---- statements ---- */

static void pr_stmt(struct rslc_pr *p, uint32_t node);

/* A constant expression, or a constructor of them, for a const
 * declaration's initialiser. */
static bool pr_node_is_const(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   struct rslc_cval cv;
   if (!n->type)
      return false;
   if (n->type->kind == RSLC_TY_SCALAR || n->type->kind == RSLC_TY_VEC || n->type->kind == RSLC_TY_MAT)
      return rslc_const_eval(p->c, node, &cv);
   if (n->op == RSLC_OP_CONSTRUCT)
   {
      uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
      for (i = 0; i < cnt; i++)
         if (!pr_node_is_const(p, rslc_list_item(p->c, n->b, i)))
            return false;
      return true;
   }
   return false;
}

static void pr_decl(struct rslc_pr *p, const struct rslc_var *v, bool with_init)
{
   /* HLSL globals are uniforms unless static; MSL has constants only */
   if (p->hlsl && v->global)
      pr_s(p, "static ");
   if (p->msl && v->global)
      pr_s(p, "constant ");
   /* const needs a constant expression here; glslang under Vulkan
    * rules took a non-constant one, so that keyword is dropped */
   if (v->storage == RSLC_ST_CONST && with_init && v->init && pr_node_is_const(p, v->init))
      pr_s(p, "const ");
   pr_precision(p, v->precision, v->type);
   pr_type(p, v->type);
   pr_c(p, ' ');
   pr_var_name(p, v);
   pr_array_suffix(p, v->type);
   if (with_init && v->init)
   {
      const struct rslc_node *in = rslc_node_at(p->c, v->init);
      pr_s(p, " = ");
      if (p->hlsl && in->op == RSLC_OP_CONSTRUCT && pr_is_aggregate(in->type)
            && pr_hoisted(p, v->init) == RSLC_UNSET)
         pr_initlist(p, v->init);
      else
         pr_expr(p, v->init, PR_PREC_ASSIGN);
   }
   else if (p->hlsl && with_init && v->storage == RSLC_ST_LOCAL && !v->global
         && !p->lifted[v->id] && (v->type->kind == RSLC_TY_SCALAR
            || v->type->kind == RSLC_TY_VEC || v->type->kind == RSLC_TY_MAT))
   {
      /* GLSL reads an unset local as undefined; D3DCompile refuses a
       * read it cannot prove follows a write, so the local starts at 0 */
      pr_s(p, " = (");
      pr_type(p, v->type);
      pr_s(p, ")0");
   }
}

static bool pr_hoist_add(struct rslc_pr *p, uint32_t node, uint32_t temp)
{
   if (p->nhoist + 2 > p->hoist_cap)
   {
      uint32_t  ncap = p->hoist_cap ? p->hoist_cap * 2 : 16;
      uint32_t *nh   = (uint32_t*)rslc_arena_zalloc(p->c, ncap * sizeof(*nh));
      if (!nh)
      {
         p->ok = false;
         return false;
      }
      if (p->nhoist)
         memcpy(nh, p->hoist, p->nhoist * sizeof(*nh));
      p->hoist     = nh;
      p->hoist_cap = ncap;
   }
   p->hoist[p->nhoist++] = node;
   p->hoist[p->nhoist++] = temp;
   return true;
}

/* HLSL: hoists the aggregate constructors of an expression into
 * temporaries declared before the statement, innermost first.  A
 * constructor that is an initialiser list (@initlist) stays where it
 * is and only its arguments are visited. */
static void pr_hoist(struct rslc_pr *p, uint32_t node, bool initlist)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node || !p->ok)
      return;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
      case RSLC_OP_VAR:
         return;
      case RSLC_OP_MEMBER:
      case RSLC_OP_SWIZZLE:
      case RSLC_OP_CONVERT:
      case RSLC_OP_UNARY:
         pr_hoist(p, n->a, false);
         return;
      case RSLC_OP_CALL:
      case RSLC_OP_BUILTIN:
      case RSLC_OP_CONSTRUCT:
      {
         bool agg = n->op == RSLC_OP_CONSTRUCT && pr_is_aggregate(n->type);
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
         {
            uint32_t an = rslc_list_item(p->c, n->b, i);
            const struct rslc_node *a = rslc_node_at(p->c, an);
            pr_hoist(p, an, agg && a->op == RSLC_OP_CONSTRUCT && pr_is_aggregate(a->type));
         }
         if (agg && !initlist)
         {
            uint32_t temp = p->ntemps++;
            pr_type(p, n->type);
            pr_c(p, ' ');
            pr_temp_name(p, temp);
            pr_array_suffix(p, n->type);
            pr_s(p, " = ");
            pr_initlist(p, node);
            pr_c(p, ';');
            pr_nl(p);
            pr_hoist_add(p, node, temp);
         }
         return;
      }
      default:
         pr_hoist(p, n->a, false);
         pr_hoist(p, n->b, false);
         pr_hoist(p, n->c, false);
         return;
   }
}

/* Whether an expression holds an aggregate constructor, which a loop
 * condition or iteration expression cannot carry in HLSL. */
static bool pr_has_aggregate(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node)
      return false;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
      case RSLC_OP_VAR:
         return false;
      case RSLC_OP_MEMBER:
      case RSLC_OP_SWIZZLE:
      case RSLC_OP_CONVERT:
      case RSLC_OP_UNARY:
         return pr_has_aggregate(p, n->a);
      case RSLC_OP_CALL:
      case RSLC_OP_BUILTIN:
      case RSLC_OP_CONSTRUCT:
         if (n->op == RSLC_OP_CONSTRUCT && pr_is_aggregate(n->type))
            return true;
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            if (pr_has_aggregate(p, rslc_list_item(p->c, n->b, i)))
               return true;
         return false;
      default:
         return pr_has_aggregate(p, n->a) || pr_has_aggregate(p, n->b)
            || pr_has_aggregate(p, n->c);
   }
}


/* MSL: a reference cannot bind to a vector component, so one passed
 * to an out or inout parameter goes through a temporary, copied in
 * here and back after the statement. */
static void pr_msl_hoist(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node || !p->ok)
      return;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
      case RSLC_OP_VAR:
         return;
      case RSLC_OP_CALL:
      {
         const struct rslc_func *f = p->c->prog.funcs[n->a];
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
         {
            uint32_t an = rslc_list_item(p->c, n->b, i);
            const struct rslc_node *a = rslc_node_at(p->c, an);
            bool component = false;
            pr_msl_hoist(p, an);
            if (i >= f->nparams || f->params[i]->dir == RSLC_DIR_IN)
               continue;
            if (a->op == RSLC_OP_SWIZZLE)
               component = true;
            else if (a->op == RSLC_OP_INDEX)
               component = rslc_node_at(p->c, a->a)->type->kind == RSLC_TY_VEC;
            if (!component)
               continue;
            if (p->nwb >= 16)
            {
               rslc_err(p->c, "msl: too many component out-arguments in one statement", NULL, n->line);
               p->ok = false;
               return;
            }
            pr_type(p, a->type);
            pr_c(p, ' ');
            pr_temp_name(p, p->ntemps);
            pr_s(p, " = ");
            pr_expr(p, an, PR_PREC_ASSIGN);
            pr_c(p, ';');
            pr_nl(p);
            p->wb[p->nwb++] = an;
            if (!pr_hoist_add(p, an, p->ntemps))
               return;
            p->ntemps++;
         }
         return;
      }
      case RSLC_OP_MEMBER: case RSLC_OP_SWIZZLE: case RSLC_OP_CONVERT:
      case RSLC_OP_UNARY:
         pr_msl_hoist(p, n->a);
         return;
      case RSLC_OP_BUILTIN: case RSLC_OP_CONSTRUCT:
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            pr_msl_hoist(p, rslc_list_item(p->c, n->b, i));
         return;
      default:
         pr_msl_hoist(p, n->a);
         pr_msl_hoist(p, n->b);
         pr_msl_hoist(p, n->c);
         return;
   }
}

static void pr_msl_hoist_stmt(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   p->nhoist = 0;
   p->nwb    = 0;
   switch (n->op)
   {
      case RSLC_OP_DECL:
         pr_msl_hoist(p, p->c->prog.vars[n->a]->init);
         break;
      case RSLC_OP_EXPR:
      case RSLC_OP_IF:
      case RSLC_OP_SWITCH:
      case RSLC_OP_RETURN:
         pr_msl_hoist(p, n->a);
         break;
      default:
         break;
   }
}

/* ... and the copies back, once the statement has printed. */
static void pr_msl_writeback(struct rslc_pr *p)
{
   uint32_t i, nwb = p->nwb;
   if (!nwb)
      return;
   p->nwb    = 0;
   p->nhoist = 0;   /* the arguments print as themselves again */
   for (i = 0; i < nwb; i++)
   {
      uint32_t temp = p->ntemps - nwb + i;
      pr_nl(p);
      pr_expr(p, p->wb[i], PR_PREC_UNARY);
      pr_s(p, " = ");
      pr_temp_name(p, temp);
      pr_c(p, ';');
   }
}

/* The hoisting a statement needs before it prints. */
static void pr_hoist_stmt(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   p->nhoist = 0;   /* temporaries live in the statement's own scope */
   switch (n->op)
   {
      case RSLC_OP_DECL:
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         if (v->init)
         {
            const struct rslc_node *in = rslc_node_at(p->c, v->init);
            pr_hoist(p, v->init, in->op == RSLC_OP_CONSTRUCT && pr_is_aggregate(in->type));
         }
         break;
      }
      case RSLC_OP_EXPR:
      case RSLC_OP_RETURN:
      case RSLC_OP_IF:
      case RSLC_OP_SWITCH:
         pr_hoist(p, n->a, false);
         break;
      case RSLC_OP_FOR:
      {
         uint32_t init = rslc_list_item(p->c, n->b, 0);
         if (init)
         {
            const struct rslc_node *in = rslc_node_at(p->c, init);
            if (in->op == RSLC_OP_BLOCK && in->b)
            {
               uint32_t k, cnt = rslc_list_len(p->c, in->b);
               for (k = 0; k < cnt; k++)
               {
                  const struct rslc_node *d = rslc_node_at(p->c, rslc_list_item(p->c, in->b, k));
                  pr_hoist(p, p->c->prog.vars[d->a]->init, false);
               }
            }
            else
               pr_hoist_stmt(p, init);
         }
         if (pr_has_aggregate(p, rslc_list_item(p->c, n->b, 1))
               || pr_has_aggregate(p, rslc_list_item(p->c, n->b, 2)))
         {
            rslc_err(p->c, "hlsl: aggregate constructor in a loop header", NULL, n->line);
            p->ok = false;
         }
         break;
      }
      case RSLC_OP_WHILE:
         if (pr_has_aggregate(p, n->a))
         {
            rslc_err(p->c, "hlsl: aggregate constructor in a loop header", NULL, n->line);
            p->ok = false;
         }
         break;
      case RSLC_OP_DO:
         if (pr_has_aggregate(p, n->b))
         {
            rslc_err(p->c, "hlsl: aggregate constructor in a loop header", NULL, n->line);
            p->ok = false;
         }
         break;
      default:
         break;
   }
}

/* A statement as the body of if / for / while: a block prints its
 * braces, anything else gets them. */
static void pr_body(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = node ? rslc_node_at(p->c, node) : NULL;
   if (n && n->op == RSLC_OP_BLOCK && n->aux != RSLC_BLOCK_GROUP)
   {
      pr_stmt(p, node);
      return;
   }
   pr_c(p, '{');
   p->indent++;
   if (node)
   {
      pr_nl(p);
      pr_stmt(p, node);
   }
   p->indent--;
   pr_nl(p);
   pr_c(p, '}');
}

/* A local const whose value folds is never named in the output (its
 * uses print the value), so its declaration is left out. */
static bool pr_stmt_is_silent(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   const struct rslc_var  *v;
   struct rslc_cval cv;
   if (n->op != RSLC_OP_DECL)
      return false;
   v = p->c->prog.vars[n->a];
   if (p->lifted[v->id])
      return true;
   return v->storage == RSLC_ST_CONST && v->init && !v->global
      && (v->type->kind == RSLC_TY_SCALAR || v->type->kind == RSLC_TY_VEC || v->type->kind == RSLC_TY_MAT)
      && rslc_const_eval(p->c, v->init, &cv);
}

static void pr_stmt_list(struct rslc_pr *p, uint32_t list)
{
   uint32_t i, n = list ? rslc_list_len(p->c, list) : 0;
   for (i = 0; i < n; i++)
   {
      uint32_t st = rslc_list_item(p->c, list, i);
      if (pr_stmt_is_silent(p, st))
         continue;
      pr_nl(p);
      pr_stmt(p, st);
   }
}

/* An expression statement.  HLSL takes no assignment inside ?: and
 * evaluates both of its operands, so a c ? a = x : b = y statement is
 * printed as the if / else it means. */
static void pr_expr_stmt(struct rslc_pr *p, uint32_t expr)
{
   const struct rslc_node *e = rslc_node_at(p->c, expr);
   if (p->hlsl && e->op == RSLC_OP_TERNARY)
   {
      pr_s(p, "if (");
      pr_expr(p, e->a, PR_PREC_SEQ);
      pr_s(p, ") {");
      p->indent++;
      pr_nl(p);
      pr_expr_stmt(p, e->b);
      p->indent--;
      pr_nl(p);
      pr_s(p, "} else {");
      p->indent++;
      pr_nl(p);
      pr_expr_stmt(p, e->c);
      p->indent--;
      pr_nl(p);
      pr_c(p, '}');
      return;
   }
   pr_expr(p, expr, PR_PREC_SEQ);
   pr_c(p, ';');
}

static void pr_stmt(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(p->c, node);
   if (!p->ok)
      return;
   if (p->hlsl && n->op != RSLC_OP_BLOCK)
      pr_hoist_stmt(p, node);
   if (p->msl && n->op != RSLC_OP_BLOCK)
      pr_msl_hoist_stmt(p, node);
   switch (n->op)
   {
      case RSLC_OP_BLOCK:
         if (n->aux == RSLC_BLOCK_GROUP)
         {
            /* declarators of one declaration, or an empty statement */
            uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
            unsigned printed = 0;
            for (i = 0; i < cnt; i++)
            {
               uint32_t st = rslc_list_item(p->c, n->b, i);
               if (pr_stmt_is_silent(p, st))
                  continue;
               if (printed++)
                  pr_nl(p);
               pr_stmt(p, st);
            }
            if (!printed)
               pr_c(p, ';');
            break;
         }
         pr_c(p, '{');
         p->indent++;
         pr_stmt_list(p, n->b);
         p->indent--;
         pr_nl(p);
         pr_c(p, '}');
         break;
      case RSLC_OP_DECL:
         if (!p->lifted[p->c->prog.vars[n->a]->id])
            pr_decl(p, p->c->prog.vars[n->a], true);
         pr_c(p, ';');
         break;
      case RSLC_OP_EXPR:
         pr_expr_stmt(p, n->a);
         break;
      case RSLC_OP_IF:
         pr_s(p, "if (");
         pr_expr(p, n->a, PR_PREC_SEQ);
         pr_s(p, ") ");
         pr_body(p, n->b);
         p->loops--;
         if (n->c)
         {
            const struct rslc_node *el = rslc_node_at(p->c, n->c);
            pr_s(p, " else ");
            if (el->op == RSLC_OP_IF)
               pr_stmt(p, n->c);
            else
               pr_body(p, n->c);
         }
         break;
      case RSLC_OP_FOR:
      {
         uint32_t init = rslc_list_item(p->c, n->b, 0);
         uint32_t cond = rslc_list_item(p->c, n->b, 1);
         uint32_t iter = rslc_list_item(p->c, n->b, 2);
         uint32_t body = rslc_list_item(p->c, n->b, 3);
         pr_s(p, "for (");
         if (init)
         {
            const struct rslc_node *in = rslc_node_at(p->c, init);
            if (in->op == RSLC_OP_DECL)
               pr_decl(p, p->c->prog.vars[in->a], true);
            else if (in->op == RSLC_OP_EXPR)
               pr_expr(p, in->a, PR_PREC_SEQ);
            else if (in->op == RSLC_OP_BLOCK && in->b)
            {
               /* several declarators share the type */
               uint32_t k, cnt = rslc_list_len(p->c, in->b);
               for (k = 0; k < cnt; k++)
               {
                  const struct rslc_node *d = rslc_node_at(p->c, rslc_list_item(p->c, in->b, k));
                  const struct rslc_var  *v = p->c->prog.vars[d->a];
                  if (!k)
                     pr_decl(p, v, true);
                  else
                  {
                     pr_s(p, ", ");
                     pr_var_name(p, v);
                     pr_array_suffix(p, v->type);
                     if (v->init)
                     {
                        pr_s(p, " = ");
                        pr_expr(p, v->init, PR_PREC_ASSIGN);
                     }
                  }
               }
            }
         }
         p->loops++;
         pr_s(p, "; ");
         if (cond)
            pr_expr(p, cond, PR_PREC_SEQ);
         pr_s(p, "; ");
         if (iter)
            pr_expr(p, iter, PR_PREC_SEQ);
         pr_s(p, ") ");
         pr_body(p, body);
         p->loops--;
         break;
      }
      case RSLC_OP_WHILE:
         p->loops++;
         pr_s(p, "while (");
         pr_expr(p, n->a, PR_PREC_SEQ);
         pr_s(p, ") ");
         pr_body(p, n->b);
         break;
      case RSLC_OP_DO:
         p->loops++;
         pr_s(p, "do ");
         pr_body(p, n->a);
         pr_s(p, " while (");
         pr_expr(p, n->b, PR_PREC_SEQ);
         p->loops--;
         pr_s(p, ");");
         break;
      case RSLC_OP_SWITCH:
      {
         uint32_t i, cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         bool braced = false;   /* MSL: the open case section is in braces */
         pr_s(p, "switch (");
         pr_expr(p, n->a, PR_PREC_SEQ);
         pr_s(p, ") {");
         p->indent++;
         for (i = 0; i < cnt; i++)
         {
            uint32_t sn = rslc_list_item(p->c, n->b, i);
            const struct rslc_node *s = rslc_node_at(p->c, sn);
            if (s->op == RSLC_OP_CASE)
            {
               uint32_t k;
               if (braced)
               {
                  pr_nl(p);
                  pr_c(p, '}');
                  braced = false;
               }
               p->indent--;
               pr_nl(p);
               if (s->a)
               {
                  const struct rslc_type *st = rslc_node_at(p->c, n->a)->type;
                  struct rslc_cval cv;
                  pr_s(p, "case ");
                  /* GLSL before 4.00 and ES take a label of the switch's
                   * own type alone: 0 is no label for a uint */
                  if (     !p->hlsl && !p->msl && rslc_node_at(p->c, s->a)->type != st
                        && rslc_const_eval(p->c, s->a, &cv))
                  {
                     cv.type = st;
                     pr_cval(p, st, &cv);
                  }
                  else
                     pr_expr(p, s->a, PR_PREC_SEQ);
                  pr_c(p, ':');
               }
               else
                  pr_s(p, "default:");
               /* Metal is C++: a jump to a later case may not cross
                * a declaration, so a section that declares, with a
                * case after it, is a block */
               if (p->msl)
               {
                  bool decl = false;
                  for (k = i + 1; k < cnt; k++)
                  {
                     const struct rslc_node *t = rslc_node_at(p->c, rslc_list_item(p->c, n->b, k));
                     if (t->op == RSLC_OP_CASE)
                     {
                        if (decl)
                        {
                           pr_s(p, " {");
                           braced = true;
                        }
                        break;
                     }
                     if (t->op == RSLC_OP_DECL)
                        decl = true;
                  }
               }
               p->indent++;
               continue;
            }
            pr_nl(p);
            pr_stmt(p, sn);
         }
         if (braced)
         {
            pr_nl(p);
            pr_c(p, '}');
         }
         p->indent--;
         pr_nl(p);
         pr_c(p, '}');
         break;
      }
      case RSLC_OP_CASE:
         break;
      case RSLC_OP_BREAK:
         pr_s(p, "break;");
         break;
      case RSLC_OP_CONTINUE:
         pr_s(p, "continue;");
         break;
      case RSLC_OP_RETURN:
         pr_s(p, "return");
         if (n->a)
         {
            pr_c(p, ' ');
            pr_expr(p, n->a, PR_PREC_SEQ);
         }
         pr_c(p, ';');
         break;
      case RSLC_OP_DISCARD:
         pr_s(p, p->msl ? "discard_fragment();" : "discard;");
         break;
      default:
         rslc_err(p->c, "unsupported statement", NULL, n->line);
         p->ok = false;
         break;
   }
   if (p->msl)
      pr_msl_writeback(p);
}

/* ---- declarations ---- */

/* name NULL: the struct's own name */
static void pr_struct(struct rslc_pr *p, const struct rslc_type *t, const char *name)
{
   uint32_t i;
   pr_s(p, "struct ");
   if (name)
      pr_s(p, name);
   else
      pr_ident(p, t->name);
   pr_s(p, " {");
   p->indent++;
   for (i = 0; i < t->nfields; i++)
   {
      const struct rslc_field *f = &t->fields[i];
      pr_nl(p);
      pr_precision(p, f->precision, f->type);
      pr_type(p, f->type);
      pr_c(p, ' ');
      pr_ident(p, f->name);
      pr_array_suffix(p, f->type);
      pr_c(p, ';');
   }
   p->indent--;
   pr_nl(p);
   pr_s(p, "};");
   pr_nl(p);
}

/* Whether control can reach the end of a statement: a return or
 * discard ends it, an if ends when both arms do, and a block when its
 * last statement does. */
static bool pr_falls_off(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t cnt;
   if (!node)
      return true;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_RETURN:
      case RSLC_OP_DISCARD:
         return false;
      case RSLC_OP_IF:
         return !n->c || pr_falls_off(p, n->b) || pr_falls_off(p, n->c);
      case RSLC_OP_BLOCK:
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         return !cnt || pr_falls_off(p, rslc_list_item(p->c, n->b, cnt - 1));
      default:
         return true;
   }
}

static void pr_func_head(struct rslc_pr *p, const struct rslc_func *f)
{
   uint32_t i;
   if (p->hlsl && f->ret->kind == RSLC_TY_ARRAY)
   {
      rslc_err(p->c, "hlsl: a function returning an array", NULL, f->line);
      p->ok = false;
      return;
   }
   if (p->msl)
      pr_s(p, RSLC_MSL_FN);
   pr_type_full(p, f->ret);
   pr_c(p, ' ');
   if ((p->hlsl || p->msl) && f == p->c->prog.main_fn)
      pr_s(p, "rslc_main");   /* main is the wrapper around it */
   else
      pr_ident(p, f->name);
   pr_c(p, '(');
   for (i = 0; i < f->nparams; i++)
   {
      const struct rslc_var *v = f->params[i];
      if (i)
         pr_s(p, ", ");
      if (p->msl)
      {
         /* out and inout by reference; a sampler as its pair */
         if (RSLC_TY_IS_SAMPLER(v->type->kind))
         {
            pr_type(p, v->type);
            pr_c(p, ' ');
            pr_var_name(p, v);
            pr_s(p, ", sampler ");
            pr_var_name(p, v);
            pr_s(p, "Smplr");
            continue;
         }
         if (v->dir != RSLC_DIR_IN)
            pr_s(p, "thread ");
         pr_type(p, v->type);
         pr_s(p, v->dir != RSLC_DIR_IN ? "& " : " ");
         pr_var_name(p, v);
         continue;
      }
      if (v->dir == RSLC_DIR_OUT)
         pr_s(p, "out ");
      else if (v->dir == RSLC_DIR_INOUT)
         pr_s(p, "inout ");
      pr_precision(p, v->precision, v->type);
      pr_type(p, v->type);
      pr_c(p, ' ');
      if (p->hlsl)
         pr_var_name(p, v);
      else if (v->name)
         pr_ident(p, v->name);
      else
         pr_c(p, '_');
      pr_array_suffix(p, v->type);
      if (p->hlsl && RSLC_TY_IS_SAMPLER(v->type->kind))
      {
         /* the texture's sampler state travels with it */
         pr_s(p, ", SamplerState _");
         pr_var_name(p, v);
         pr_s(p, "_sampler");
      }
   }
   if (p->msl)
   {
      bool first = f->nparams == 0;
      pr_msl_env(p, f, true, &first);
   }
   pr_c(p, ')');
}

/* HLSL: the helper functions a builtin call needs, noted before
 * anything prints so they can go first. */
static void pr_hl_note(struct rslc_pr *p, const struct rslc_node *n)
{
   const struct rslc_type *t;
   switch (n->a)
   {
      case RSLC_BFN_MOD:             p->hl_uses |= RSLC_HL_MOD; break;
      case RSLC_BFN_PACKUNORM2X16:   p->hl_uses |= RSLC_HL_PACK_UNORM2; break;
      case RSLC_BFN_UNPACKUNORM2X16: p->hl_uses |= RSLC_HL_UNPACK_UNORM2; break;
      case RSLC_BFN_PACKSNORM2X16:   p->hl_uses |= RSLC_HL_PACK_SNORM2; break;
      case RSLC_BFN_UNPACKSNORM2X16: p->hl_uses |= RSLC_HL_UNPACK_SNORM2; break;
      case RSLC_BFN_PACKUNORM4X8:    p->hl_uses |= RSLC_HL_PACK_UNORM4; break;
      case RSLC_BFN_UNPACKUNORM4X8:  p->hl_uses |= RSLC_HL_UNPACK_UNORM4; break;
      case RSLC_BFN_PACKSNORM4X8:    p->hl_uses |= RSLC_HL_PACK_SNORM4; break;
      case RSLC_BFN_UNPACKSNORM4X8:  p->hl_uses |= RSLC_HL_UNPACK_SNORM4; break;
      case RSLC_BFN_PACKHALF2X16:    p->hl_uses |= RSLC_HL_PACK_HALF; break;
      case RSLC_BFN_UNPACKHALF2X16:  p->hl_uses |= RSLC_HL_UNPACK_HALF; break;
      case RSLC_BFN_TEXTUREQUERYLEVELS: p->hl_uses |= RSLC_HL_LEVELS; break;
      case RSLC_BFN_TEXTUREGATHER:
      case RSLC_BFN_TEXTUREGATHEROFFSET:
         if (p->hlsl && p->version < 41)
            p->hl_uses |= RSLC_HL_GATHER;
         break;
      case RSLC_BFN_BITFIELDINSERT:  p->hl_uses |= RSLC_HL_BFI; break;
      case RSLC_BFN_MATRIXCOMPMULT:
         t = rslc_node_at(p->c, rslc_list_item(p->c, n->b, 0))->type;
         p->hl_uses |= t->cols == 2 ? RSLC_HL_CMUL2 : t->cols == 3 ? RSLC_HL_CMUL3 : RSLC_HL_CMUL4;
         break;
      case RSLC_BFN_FINDLSB:         p->hl_uses |= RSLC_HL_FINDLSB; break;
      case RSLC_BFN_FINDMSB:
         p->hl_uses |= n->type->base == RSLC_BASE_INT ? RSLC_HL_FINDMSB_I : RSLC_HL_FINDMSB_U;
         break;
      case RSLC_BFN_BITFIELDEXTRACT:
         p->hl_uses |= n->type->base == RSLC_BASE_INT ? RSLC_HL_BFE_I : RSLC_HL_BFE_U;
         break;
      case RSLC_BFN_INVERSE:
         t = rslc_node_at(p->c, rslc_list_item(p->c, n->b, 0))->type;
         p->hl_uses |= t->cols == 2 ? RSLC_HL_INV2 : t->cols == 3 ? RSLC_HL_INV3 : RSLC_HL_INV4;
         break;
      case RSLC_BFN_TEXTURESIZE:
         t = rslc_node_at(p->c, rslc_list_item(p->c, n->b, 0))->type;
         if (t->kind != RSLC_TY_SAMPLER2D)
         {
            p->hl_uses |= RSLC_HL_SIZE_X;
            break;
         }
         p->hl_uses |= t->base == RSLC_BASE_INT ? RSLC_HL_SIZE_I
            : t->base == RSLC_BASE_UINT ? RSLC_HL_SIZE_U : RSLC_HL_SIZE_F;
         break;
      default:
         break;
   }
}

/* Marks the block members a reachable function reads, for the
 * reflection table. */
static void pr_mark_members(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node)
      return;
   n = rslc_node_at(p->c, node);
   if (n->op == RSLC_OP_FOR || n->op == RSLC_OP_WHILE || n->op == RSLC_OP_DO)
      p->hl_uses |= RSLC_HL_LOOP;
   else if (n->op == RSLC_OP_TERNARY && n->type->kind == RSLC_TY_STRUCT)
      p->hl_uses |= RSLC_HL_SELECT;
   switch (n->op)
   {
      case RSLC_OP_CONST:
         return;
      case RSLC_OP_VAR:
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         p->used[n->a] = 1;
         if (v->storage == RSLC_ST_MEMBER && p->active[v->block])
            p->active[v->block][v->member] = 1;
         else if (v->storage == RSLC_ST_BLOCK && p->active[v->block])
            memset(p->active[v->block], 1, p->c->prog.blocks[v->block].type->nfields);
         return;
      }
      case RSLC_OP_MEMBER:
      {
         const struct rslc_node *bn = rslc_node_at(p->c, n->a);
         if (bn->op == RSLC_OP_VAR && p->c->prog.vars[bn->a]->storage == RSLC_ST_BLOCK)
         {
            const struct rslc_var *bv = p->c->prog.vars[bn->a];
            if (p->active[bv->block])
               p->active[bv->block][n->b] = 1;
            return;
         }
         pr_mark_members(p, n->a);
         return;
      }
      case RSLC_OP_DECL:
         pr_mark_members(p, p->c->prog.vars[n->a]->init);
         return;
      case RSLC_OP_SWIZZLE: case RSLC_OP_CONVERT: case RSLC_OP_EXPR:
      case RSLC_OP_RETURN: case RSLC_OP_CASE:
         pr_mark_members(p, n->a);
         return;
      case RSLC_OP_CALL: case RSLC_OP_BUILTIN: case RSLC_OP_CONSTRUCT:
      case RSLC_OP_BLOCK: case RSLC_OP_FOR: case RSLC_OP_SWITCH:
         if (n->op == RSLC_OP_SWITCH)
            pr_mark_members(p, n->a);
         if (n->op == RSLC_OP_BUILTIN && n->a >= RSLC_BFN_PACKUNORM2X16 && n->a <= RSLC_BFN_UNPACKHALF2X16)
            p->uses_packing = true;
         if (n->op == RSLC_OP_BUILTIN && n->a >= RSLC_BFN_FLOATBITSTOINT && n->a <= RSLC_BFN_UINTBITSTOFLOAT)
            p->uses_bitcast = true;
         if (n->op == RSLC_OP_BUILTIN && (p->hlsl || p->msl))
            pr_hl_note(p, n);
         if (n->op == RSLC_OP_BUILTIN)
         {
            if (     (n->a >= RSLC_BFN_UADDCARRY && n->a <= RSLC_BFN_FINDMSB)
                  || n->a == RSLC_BFN_FREXP || n->a == RSLC_BFN_LDEXP)
               p->uses_gpu5 = true;
            else if (n->a >= RSLC_BFN_DFDXFINE && n->a <= RSLC_BFN_FWIDTHCOARSE)
               p->uses_derivctl = true;
            else if (n->a == RSLC_BFN_TEXTUREQUERYLEVELS)
               p->uses_levels = true;
            else if (n->a == RSLC_BFN_TEXTUREQUERYLOD)
               p->uses_lod = true;
            p->es_helpers |= pr_es_helper(p, n);
         }
         if (n->op == RSLC_OP_CONSTRUCT && PR_IS_NESTED(n->type))
         {
            cnt = rslc_list_len(p->c, n->b);
            for (i = 0; i < cnt; i++)
               if (rslc_node_at(p->c, rslc_list_item(p->c, n->b, i))->op != RSLC_OP_CONSTRUCT)
                  p->flat_arrays = false;
         }
         if (n->op == RSLC_OP_BUILTIN && (n->a == RSLC_BFN_TEXTUREGATHER || n->a == RSLC_BFN_TEXTUREGATHEROFFSET))
         {
            unsigned base_args = n->a == RSLC_BFN_TEXTUREGATHER ? 2 : 3;
            struct rslc_cval cv;
            p->uses_gather = true;
            cnt = rslc_list_len(p->c, n->b);
            if (cnt == base_args + 1
                  && !(rslc_const_eval(p->c, rslc_list_item(p->c, n->b, cnt - 1), &cv) && cv.v[0] == 0))
               p->uses_gather_comp = true;
         }
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            pr_mark_members(p, rslc_list_item(p->c, n->b, i));
         return;
      case RSLC_OP_INDEX:
         /* an array out of an array of them, and not one of its elements */
         if (n->type->kind == RSLC_TY_ARRAY)
            p->flat_arrays = false;
         while (rslc_node_at(p->c, n->a)->op == RSLC_OP_INDEX)
         {
            pr_mark_members(p, n->b);
            n = rslc_node_at(p->c, n->a);
         }
         pr_mark_members(p, n->a);
         pr_mark_members(p, n->b);
         return;
      default:
         pr_mark_members(p, n->a);
         pr_mark_members(p, n->b);
         pr_mark_members(p, n->c);
         return;
   }
}

static void pr_block_decl(struct rslc_pr *p, unsigned idx)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[idx];
   const char *type_name = b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO");
   const char *inst      = pr_block_instance(p, idx);
   uint32_t i;
   if (p->names && idx < 2)
   {
      const char *forced = b->push ? p->names->push_block : p->names->ubo_block;
      if (forced)
         type_name = forced;
   }
   if (p->names && p->names->flatten)
   {
      uint32_t slots = pr_flat_slots(p, idx);
      if (!slots)
      {
         rslc_err(p->c, "glsl: the block does not flatten into vec4s", NULL, b->line);
         p->ok = false;
         return;
      }
      pr_s(p, p->es ? "uniform highp vec4 " : "uniform vec4 ");
      pr_s(p, type_name);
      pr_c(p, '[');
      pr_u(p, slots);
      pr_s(p, "];");
      pr_nl(p);
      return;
   }
   if (b->push && !p->cafe)
   {
      /* no push constants in GLSL: a struct and one uniform of it */
      pr_struct(p, b->type, type_name);
      pr_s(p, "uniform ");
      pr_s(p, type_name);
      pr_c(p, ' ');
      pr_s(p, inst ? inst : "_push");
      pr_c(p, ';');
      pr_nl(p);
      return;
   }
   /* CafeGLSL takes the push block as a second uniform block, laid out
    * as the source declared it; the runtime reads offsets back from
    * the .gsh */
#ifdef RSLC_EXTENDED
   if (b->buffer)
   {
      pr_s(p, b->std140 ? "layout(std140) " : "layout(std430) ");
      if (b->readonly)
         pr_s(p, "readonly ");
      if (b->coherent)
         pr_s(p, "coherent ");
      pr_s(p, "buffer ");
   }
   else
   {
#endif
   if (!b->push || b->std140)
      pr_s(p, "layout(std140) ");
   pr_s(p, "uniform ");
#ifdef RSLC_EXTENDED
   }
#endif
   pr_s(p, type_name);
   pr_s(p, " {");
   p->indent++;
   for (i = 0; i < b->type->nfields; i++)
   {
      const struct rslc_field *f = &b->type->fields[i];
      pr_nl(p);
      pr_precision(p, f->precision, f->type);
      pr_type(p, f->type);
      pr_c(p, ' ');
      pr_ident(p, f->name);
      pr_array_suffix(p, f->type);
      pr_c(p, ';');
   }
   p->indent--;
   pr_nl(p);
   pr_c(p, '}');
   if (inst)
   {
      pr_c(p, ' ');
      pr_s(p, inst);
   }
   pr_c(p, ';');
   pr_nl(p);
}

static bool pr_type_is_integer(const struct rslc_type *t)
{
   while (t->kind == RSLC_TY_ARRAY)
      t = t->elem;
   return (t->kind == RSLC_TY_SCALAR || t->kind == RSLC_TY_VEC)
      && (t->base == RSLC_BASE_INT || t->base == RSLC_BASE_UINT);
}

#ifdef RSLC_EXTENDED
/* An in / out block, matched across stages by its block name. */
static void pr_ioblock_decl(struct rslc_pr *p, const struct rslc_var *v, bool is_in)
{
   const struct rslc_type *bt = v->type;
   uint32_t k;
   while (bt->kind == RSLC_TY_ARRAY)
      bt = bt->elem;
   if (v->location != RSLC_UNSET && !p->es)
   {
      pr_s(p, "layout(location = ");
      pr_u(p, v->location);
      pr_s(p, ") ");
   }
   pr_s(p, is_in ? "in " : "out ");
   pr_ident(p, bt->name);
   pr_s(p, " {");
   pr_nl(p);
   for (k = 0; k < bt->nfields; k++)
   {
      const struct rslc_field *f = &bt->fields[k];
      pr_s(p, "   ");
      if (f->interp == RSLC_INTERP_FLAT || pr_type_is_integer(f->type))
         pr_s(p, "flat ");
      else if (f->interp == RSLC_INTERP_NOPERSPECTIVE && !p->es)
         pr_s(p, "noperspective ");
      if (f->quals & RSLC_VQ_CENTROID)
         pr_s(p, "centroid ");
      if (f->quals & RSLC_VQ_SAMPLE)
         pr_s(p, "sample ");
      pr_type(p, f->type);
      pr_c(p, ' ');
      pr_ident(p, f->name);
      pr_array_suffix(p, f->type);
      pr_c(p, ';');
      pr_nl(p);
   }
   pr_s(p, "} ");
   pr_var_name(p, v);
   pr_array_suffix(p, v->type);
   pr_c(p, ';');
   pr_nl(p);
}
#endif

#ifdef RSLC_EXTENDED
/* GLSL, GL_EXT_shader_framebuffer_fetch: the colour output an input
 * attachment reads, the one at its index (an output without a location
 * is at 0); it prints inout.  Every attachment must find one. */
static bool pr_fb_fetch_output(struct rslc_pr *p, const struct rslc_var *in)
{
   const struct rslc_prog *pr = &p->c->prog;
   const struct rslc_var  *out = NULL;
   uint32_t i;
   if (p->c->opts->fb_fetch != RSLC_FB_FETCH_EXT)
      return true;
   for (i = 0; i < pr->noutputs && !out; i++)
   {
      const struct rslc_var *v = pr->outputs[i];
      if (v->index)
         continue;
      if (v->location == in->member || (v->location == RSLC_UNSET && in->member == 0))
         out = v;
   }
   if (!out || (p->fb_out && p->fb_out != out))
      return false;
   p->fb_out = out;
   return true;
}
#endif

static void pr_io_decl(struct rslc_pr *p, const struct rslc_var *v, bool is_in)
{
   bool layout_ok = p->es ? p->version >= 300 : p->version >= 330;
   bool fragment  = p->c->stage == RSLC_STAGE_FRAGMENT;
#ifdef RSLC_EXTENDED
   if (v->quals & RSLC_VQ_PERVERTEX)
      return;   /* gl_in is the stage's own */
   if (v->quals & RSLC_VQ_IOBLOCK)
   {
      pr_ioblock_decl(p, v, is_in);
      return;
   }
#endif
   /* fragment outputs keep their location; attributes and varyings are
    * bound by name by the driver.  CafeGLSL takes a location on every
    * in and out, as the Wii U lane has always handed it. */
   if ((p->cafe || (layout_ok && fragment && !is_in)) && v->location != RSLC_UNSET)
   {
      pr_s(p, "layout(location = ");
      pr_u(p, v->location);
      if (v->index)
      {
         pr_s(p, ", index = ");
         pr_u(p, v->index);
      }
      pr_s(p, ") ");
   }
   /* an attribute is not interpolated, and says nothing of it */
   if (is_in ? p->c->stage != RSLC_STAGE_VERTEX : !fragment)
   {
      if (v->interp == RSLC_INTERP_FLAT || pr_type_is_integer(v->type))
         pr_s(p, "flat ");   /* integer varyings must be flat in both stages */
      else if (v->interp == RSLC_INTERP_NOPERSPECTIVE && !p->es)
         pr_s(p, "noperspective ");
   }
   if (v->quals & RSLC_VQ_CENTROID)
      pr_s(p, "centroid ");
   if (v->quals & RSLC_VQ_SAMPLE)
      pr_s(p, "sample ");
#ifdef RSLC_EXTENDED
   if (v == p->fb_out)
      pr_s(p, "inout ");
   else
#endif
   pr_s(p, is_in ? "in " : "out ");
   pr_precision(p, v->precision, v->type);
   pr_type(p, v->type);
   pr_c(p, ' ');
   pr_var_name(p, v);
   pr_array_suffix(p, v->type);
   pr_c(p, ';');
   pr_nl(p);
}

/* Whether a global's initialiser is a constant expression (or a
 * constructor of constants) that prints with the declaration. */
static bool pr_global_init_in_place(struct rslc_pr *p, const struct rslc_var *v)
{
   return v->init && pr_node_is_const(p, v->init);
}

/* Globals, then prototypes and bodies for the functions main reaches:
 * a global's constant initialiser prints in place, any other runs at
 * the top of main. */
#ifdef RSLC_EXTENDED
/* A storage image's layout format by its RSLC_IMGFMT_* (SPIR-V) value. */
static const char *pr_image_format(unsigned fmt)
{
   switch (fmt)
   {
      case RSLC_IMGFMT_RGBA32F:  return "rgba32f";
      case RSLC_IMGFMT_RGBA16F:  return "rgba16f";
      case RSLC_IMGFMT_R32F:     return "r32f";
      case RSLC_IMGFMT_RGBA8:    return "rgba8";
      case RSLC_IMGFMT_RG8:      return "rg8";
      case RSLC_IMGFMT_R8:       return "r8";
      case RSLC_IMGFMT_RGBA32I:  return "rgba32i";
      case RSLC_IMGFMT_RGBA16I:  return "rgba16i";
      case RSLC_IMGFMT_RGBA8I:   return "rgba8i";
      case RSLC_IMGFMT_R32I:     return "r32i";
      case RSLC_IMGFMT_RGBA32UI: return "rgba32ui";
      case RSLC_IMGFMT_RGBA16UI: return "rgba16ui";
      case RSLC_IMGFMT_RGBA8UI:  return "rgba8ui";
      default:                   return "r32ui";
   }
}
#endif

static void pr_globals_and_funcs(struct rslc_pr *p)
{
   struct rslc_ctx        *c  = p->c;
   const struct rslc_prog *pr = &c->prog;
   uint32_t i;

   p->nhoist = 0;
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!v->global || (v->storage != RSLC_ST_GLOBAL && v->storage != RSLC_ST_CONST))
         continue;
      if (v->storage == RSLC_ST_CONST && !p->used[i])
         continue;   /* a constant nothing reachable names */
      if (p->lifted[i])
         continue;   /* printed ahead of everything else */
      if (p->msl && !(v->storage == RSLC_ST_CONST && pr_global_init_in_place(p, v)))
         continue;   /* a mutable global lives in main0 and travels by reference */
      p->msl_ginit = p->msl;
      pr_decl(p, v, pr_global_init_in_place(p, v));
      p->msl_ginit = false;
      pr_c(p, ';');
      pr_nl(p);
   }

   for (i = 1; i < pr->nfuncs; i++)
   {
      const struct rslc_func *f = pr->funcs[i];
      if (!p->reach[i] || !f->body || f == pr->main_fn)
         continue;
      if (p->msl)
         pr_msl_rename(p, f);
      pr_func_head(p, f);
      pr_c(p, ';');
      pr_nl(p);
   }
   for (i = 1; i < pr->nfuncs; i++)
   {
      const struct rslc_func *f = pr->funcs[i];
      if (!p->reach[i] || !f->body)
         continue;
      if (p->msl)
         pr_msl_rename(p, f);
      p->in_main = f == pr->main_fn;
      pr_func_head(p, f);
      pr_c(p, ' ');
      if (f == pr->main_fn)
      {
         const struct rslc_node *body = rslc_node_at(c, f->body);
         uint32_t k;
         pr_c(p, '{');
         p->indent++;
         for (k = 1; k < pr->nvars; k++)
         {
            const struct rslc_var *v = pr->vars[k];
            if (!v->global || !v->init || p->msl
                  || (v->storage != RSLC_ST_GLOBAL && v->storage != RSLC_ST_CONST)
                  || pr_global_init_in_place(p, v))
               continue;
            pr_nl(p);
            if (p->hlsl)
            {
               p->nhoist = 0;
               pr_hoist(p, v->init, false);
            }
            pr_var_name(p, v);
            pr_s(p, " = ");
            pr_expr(p, v->init, PR_PREC_ASSIGN);
            pr_c(p, ';');
         }
         pr_stmt_list(p, body->b);
         p->indent--;
         pr_nl(p);
         pr_c(p, '}');
      }
      else if (p->hlsl)
      {
         /* GLSL leaves undefined what a function does not write of an out
          * parameter, and the value of one that runs off its end;
          * D3DCompile refuses the function.  The value is 0; the
          * parameter only when the text is compiled again, with
          * RSLC_RETRY, as the store can cost the optimizer minutes. */
         const struct rslc_node *body = rslc_node_at(c, f->body);
         bool     outs = false;
         uint32_t k;
         pr_c(p, '{');
         p->indent++;
         for (k = 0; k < f->nparams; k++)
         {
            const struct rslc_var *v = f->params[k];
            if (v->dir != RSLC_DIR_OUT || v->type->kind == RSLC_TY_ARRAY)
               continue;
            if (!outs)
               pr_s(p, "\n#if RSLC_RETRY");
            outs = true;
            pr_nl(p);
            pr_var_name(p, v);
            pr_s(p, " = (");
            pr_type(p, v->type);
            pr_s(p, ")0;");
         }
         if (outs)
            pr_s(p, "\n#endif");
         pr_stmt_list(p, body->b);
         if (f->ret->kind != RSLC_TY_VOID && pr_falls_off(p, f->body))
         {
            pr_nl(p);
            pr_s(p, "return (");
            pr_type(p, f->ret);
            pr_s(p, ")0;");
         }
         p->indent--;
         pr_nl(p);
         pr_c(p, '}');
      }
      else
         pr_stmt(p, f->body);
      pr_nl(p);
   }
}

/* Ends the text payload and the blob around it. */
static bool pr_finish(struct rslc_pr *p, struct rslc_result *result)
{
   struct rslc_ctx *c = p->c;
   size_t text_len;
   if (!p->ok)
      return false;
   /* the text payload carries its NUL */
   if (!rslc_pbuf_putc(c, &p->out, '\0'))
      return false;
   if (c->opts->text_only)
   {
      memset(result, 0, sizeof(*result));
      result->blob     = p->out.data;
      result->blob_len = p->out.len;
      result->text     = (const char*)p->out.data;
      result->text_len = p->out.len - 1;
      return true;
   }
   text_len = p->out.len - ((struct rslc_blob_hdr*)p->out.data)->payload_off - 1;
   rslc_blob_end(c, &p->out, c->opts->dst, result);
   result->text     = (const char*)(p->out.data + ((struct rslc_blob_hdr*)p->out.data)->payload_off);
   result->text_len = text_len;
   return true;
}

static void pr_es_helpers(struct rslc_pr *p)
{
   if (p->es_helpers & PR_ES_PACK_UNORM4)
      pr_s(p, "uint rslc_packUnorm4x8(vec4 v) {\n"
            "   uvec4 b = uvec4(round(clamp(v, 0.0, 1.0) * 255.0));\n"
            "   return b.x | (b.y << 8u) | (b.z << 16u) | (b.w << 24u);\n}\n");
   if (p->es_helpers & PR_ES_UNPACK_UNORM4)
      pr_s(p, "vec4 rslc_unpackUnorm4x8(uint p) {\n"
            "   return vec4((uvec4(p) >> uvec4(0u, 8u, 16u, 24u)) & 255u) / 255.0;\n}\n");
   if (p->es_helpers & PR_ES_PACK_SNORM4)
      pr_s(p, "uint rslc_packSnorm4x8(vec4 v) {\n"
            "   uvec4 b = uvec4(ivec4(round(clamp(v, -1.0, 1.0) * 127.0))) & 255u;\n"
            "   return b.x | (b.y << 8u) | (b.z << 16u) | (b.w << 24u);\n}\n");
   if (p->es_helpers & PR_ES_UNPACK_SNORM4)
      pr_s(p, "vec4 rslc_unpackSnorm4x8(uint p) {\n"
            "   ivec4 b = ivec4(uvec4(p) << uvec4(24u, 16u, 8u, 0u)) >> 24;\n"
            "   return clamp(vec4(b) / 127.0, -1.0, 1.0);\n}\n");
   if (p->es_helpers & PR_ES_BITCOUNT)
   {
      static const char *const sfx[4] = { "int", "ivec2", "ivec3", "ivec4" };
      static const char *const ufx[4] = { "uint", "uvec2", "uvec3", "uvec4" };
      unsigned i;
      for (i = 0; i < 8; i++)
      {
         const char *u = ufx[i >> 1];
         pr_s(p, sfx[i >> 1]);
         pr_s(p, " rslc_bitCount(");
         pr_s(p, i & 1 ? u : sfx[i >> 1]);
         pr_s(p, " x) {\n   ");
         pr_s(p, u);
         pr_s(p, " v = ");
         pr_s(p, u);
         pr_s(p, "(x);\n"
               "   v -= (v >> 1u) & 0x55555555u;\n"
               "   v = (v & 0x33333333u) + ((v >> 2u) & 0x33333333u);\n"
               "   v = (((v + (v >> 4u)) & 0x0f0f0f0fu) * 0x01010101u) >> 24u;\n"
               "   return ");
         pr_s(p, sfx[i >> 1]);
         pr_s(p, "(v);\n}\n");
      }
   }
   if (p->es_helpers & PR_ES_FINDLSB)
   {
      /* the bits below the lowest set one; none set counts 32, wants -1 */
      static const char *const ty[8] = { "int", "uint", "ivec2", "uvec2",
         "ivec3", "uvec3", "ivec4", "uvec4" };
      unsigned i;
      for (i = 0; i < 8; i++)
      {
         const char *t = ty[i & ~1u];
         const char *u = ty[i | 1u];
         pr_s(p, t);
         pr_s(p, " rslc_findLSB(");
         pr_s(p, ty[i]);
         pr_s(p, " x) {\n   ");
         pr_s(p, u);
         pr_s(p, " v = ");
         pr_s(p, u);
         pr_s(p, "(x);\n   return rslc_bitCount((v & (~v + 1u)) - 1u) - 33 * ");
         pr_s(p, t);
         pr_s(p, i < 2 ? "(v == 0u);\n}\n" : "(equal(v, ");
         if (i >= 2)
         {
            pr_s(p, u);
            pr_s(p, "(0u)));\n}\n");
         }
      }
   }
   if (p->es_helpers & (PR_ES_GATHER | PR_ES_IGATHER | PR_ES_UGATHER))
   {
      /* The four texels at their centres, where a filter takes nothing of
       * the next one, and through the sampler, whose wrap mode holds. */
      static const char *const pre[3] = { "", "i", "u" };
      unsigned i;
      for (i = 0; i < 3; i++)
      {
         if (!(p->es_helpers & (PR_ES_GATHER << i)))
            continue;
         pr_s(p, pre[i]);
         pr_s(p, "vec4 rslc_textureGather(highp ");
         pr_s(p, pre[i]);
         pr_s(p, "sampler2D s, vec2 p, ivec2 o, int c) {\n"
               "   vec2 z = vec2(textureSize(s, 0));\n"
               "   vec2 f = floor(p * z - 0.5) + vec2(o) + 0.5;\n"
               "   vec4 q = vec4(f, f + 1.0) / z.xyxy;\n"
               "   return ");
         pr_s(p, pre[i]);
         pr_s(p, "vec4(textureLod(s, q.xw, 0.0)[c], textureLod(s, q.zw, 0.0)[c],\n"
               "         textureLod(s, q.zy, 0.0)[c], textureLod(s, q.xy, 0.0)[c]);\n}\n");
      }
   }
}

#ifdef RSLC_EXTENDED
/* The layer as a vertex stage's output */
#define PR_IS_LAYER_OUT(v) ((v)->storage == RSLC_ST_BUILTIN \
      && (v)->builtin == RSLC_BI_LAYER && (v)->dir == RSLC_DIR_OUT)

static bool pr_vertex_layer(const struct rslc_pr *p)
{
   const struct rslc_prog *pr = &p->c->prog;
   uint32_t i;
   for (i = 1; i < pr->nvars && p->c->stage == RSLC_STAGE_VERTEX; i++)
      if (PR_IS_LAYER_OUT(pr->vars[i]) && p->used[i])
         return true;
   return false;
}
#else
#define PR_IS_LAYER_OUT(v) 0
#endif

static bool pr_glsl(struct rslc_pr *p, struct rslc_result *result)
{
   struct rslc_ctx        *c  = p->c;
   const struct rslc_prog *pr = &c->prog;
   uint32_t i;
   char     buf[32];

   /* a flattened block reads its integer members through bitcasts */
   if (p->names && p->names->flatten)
      for (i = 0; i < RSLC_MAX_BLOCKS; i++)
      {
         uint32_t k;
         if (!pr->has_block[i])
            continue;
         for (k = 0; k < pr->blocks[i].type->nfields; k++)
            if (     pr->blocks[i].type->fields[k].type->base == RSLC_BASE_INT
                  || pr->blocks[i].type->fields[k].type->base == RSLC_BASE_UINT)
               p->uses_bitcast = true;
      }

   /* version line */
   sprintf(buf, "#version %u%s", p->version % 10000, p->es ? " es" : "");
   pr_s(p, buf);
   pr_nl(p);
   if (!p->es && p->version < 420 && p->uses_packing)
   {
      pr_s(p, "#extension GL_ARB_shading_language_packing : require");
      pr_nl(p);
   }
   if (!p->es && p->version < 330 && p->uses_bitcast)
   {
      pr_s(p, "#extension GL_ARB_shader_bit_encoding : require");
      pr_nl(p);
   }
#ifdef RSLC_EXTENDED
   for (i = 1; i < pr->nvars; i++)
      if (pr->vars[i]->storage == RSLC_ST_SUBPASS)
      {
         pr_s(p, c->opts->fb_fetch == RSLC_FB_FETCH_ARM
               ? "#extension GL_ARM_shader_framebuffer_fetch : require"
               : "#extension GL_EXT_shader_framebuffer_fetch : require");
         pr_nl(p);
         break;
      }
   if (     ((pr->early_fragment_tests && c->opts->early_z_depth_unchanged)
            || pr->depth_mode != RSLC_DEPTH_ANY)
         && (p->es || p->version < 420))
   {
      pr_s(p, p->es ? "#extension GL_EXT_conservative_depth : require"
            : "#extension GL_ARB_conservative_depth : require");
      pr_nl(p);
   }
   if (pr_vertex_layer(p))
   {
      if (p->es)
      {
         rslc_err(c, "glsl: ES has no gl_Layer in a vertex stage", NULL, 0);
         return false;
      }
      pr_s(p, "#extension GL_ARB_shader_viewport_layer_array : require");
      pr_nl(p);
   }
   if (pr->subgroup)
   {
      pr_s(p, "#extension GL_KHR_shader_subgroup_basic : require");
      pr_nl(p);
      pr_s(p, "#extension GL_KHR_shader_subgroup_arithmetic : require");
      pr_nl(p);
   }
#endif
   if (!p->es && p->version < 400 && p->uses_gather)
   {
      pr_s(p, "#extension GL_ARB_texture_gather : require");
      pr_nl(p);
   }
   if (!p->es && p->version < 400 && (p->uses_gather_comp || p->uses_gpu5))
   {
      pr_s(p, "#extension GL_ARB_gpu_shader5 : require");
      pr_nl(p);
   }
   if (!p->es && p->version < 400 && p->uses_lod)
   {
      pr_s(p, "#extension GL_ARB_texture_query_lod : require");
      pr_nl(p);
   }
   if (!p->es && p->version < 430 && p->uses_levels)
   {
      pr_s(p, "#extension GL_ARB_texture_query_levels : require");
      pr_nl(p);
   }
   if (!p->es && p->version < 430 && !p->flat_arrays)
   {
      pr_s(p, "#extension GL_ARB_arrays_of_arrays : require");
      pr_nl(p);
   }
   if (!p->es && p->version < 450 && p->uses_derivctl)
   {
      /* without the extension the plain ones do, as they may be either */
      pr_s(p, "#extension GL_ARB_derivative_control : enable\n"
            "#ifndef GL_ARB_derivative_control\n"
            "#define dFdxFine dFdx\n#define dFdyFine dFdy\n#define fwidthFine fwidth\n"
            "#define dFdxCoarse dFdx\n#define dFdyCoarse dFdy\n#define fwidthCoarse fwidth\n"
            "#endif");
      pr_nl(p);
   }
   if (p->es)
   {
      pr_s(p, "precision highp float;");
      pr_nl(p);
      pr_s(p, "precision highp int;");
      pr_nl(p);
      for (i = 0; i < pr->nsamplers; i++)
      {
         const struct rslc_type *t = pr->samplers[i]->type;
         if (t->base == RSLC_BASE_INT && !(p->sampler_prec_done & 1))
         {
            pr_s(p, "precision highp isampler2D;");
            pr_nl(p);
            p->sampler_prec_done |= 1;
         }
         if (t->base == RSLC_BASE_UINT && !(p->sampler_prec_done & 2))
         {
            pr_s(p, "precision highp usampler2D;");
            pr_nl(p);
            p->sampler_prec_done |= 2;
         }
      }
   }

   if (p->es_helpers)
      pr_es_helpers(p);

   /* struct types, in declaration order; the block types print with
    * their blocks */
   for (i = 0; i < pr->nstructs; i++)
   {
      const struct rslc_type *t = pr->structs[i];
      bool is_block = false;
      unsigned k;
      for (k = 0; k < RSLC_MAX_BLOCKS; k++)
         if (pr->has_block[k] && pr->blocks[k].type == t)
            is_block = true;
      if (!is_block && t->name)
         pr_struct(p, t, NULL);
   }

   for (i = 0; i < RSLC_MAX_BLOCKS; i++)
      if (pr->has_block[i])
         pr_block_decl(p, i);

   for (i = 0; i < pr->nsamplers; i++)
   {
      pr_s(p, "uniform ");
      pr_precision(p, pr->samplers[i]->precision, pr->samplers[i]->type);
      pr_type(p, pr->samplers[i]->type);
      pr_c(p, ' ');
      pr_var_name(p, pr->samplers[i]);
      pr_array_suffix(p, pr->samplers[i]->type);
      pr_c(p, ';');
      pr_nl(p);
   }
   if (pr->early_fragment_tests)
   {
#ifdef RSLC_EXTENDED
      /* the driver may then test depth early, as the stage does not
       * change it */
      if (c->opts->early_z_depth_unchanged)
         pr_s(p, "layout(depth_unchanged) out float gl_FragDepth;");
      else
#endif
      pr_s(p, "layout(early_fragment_tests) in;");
      pr_nl(p);
   }
   else if (pr->depth_mode != RSLC_DEPTH_ANY)
   {
      pr_s(p, pr->depth_mode == RSLC_DEPTH_GREATER ? "layout(depth_greater) out float gl_FragDepth;"
            : "layout(depth_less) out float gl_FragDepth;");
      pr_nl(p);
   }
#ifdef RSLC_EXTENDED
   if (p->c->stage == RSLC_STAGE_GEOMETRY)
   {
      static const char *const prims[] = { "", "points", "lines", "lines_adjacency",
            "triangles", "triangles_adjacency", "line_strip", "triangle_strip" };
      pr_s(p, "layout(");
      pr_s(p, prims[pr->gs_in]);
      if (pr->gs_invocations)
      {
         pr_s(p, ", invocations = ");
         pr_u(p, pr->gs_invocations);
      }
      pr_s(p, ") in;");
      pr_nl(p);
      pr_s(p, "layout(");
      pr_s(p, prims[pr->gs_out]);
      pr_s(p, ", max_vertices = ");
      pr_u(p, pr->gs_max_vertices);
      pr_s(p, ") out;");
      pr_nl(p);
   }
   if (p->c->stage == RSLC_STAGE_COMPUTE)
   {
      static const char *const axes[3] = { "local_size_x = ", ", local_size_y = ",
            ", local_size_z = " };
      unsigned k;
      pr_s(p, "layout(");
      for (k = 0; k < 3; k++)
      {
         pr_s(p, axes[k]);
         pr_u(p, pr->cs_local[k] ? pr->cs_local[k] : 1);
      }
      pr_s(p, ") in;");
      pr_nl(p);
   }
   /* storage images, with their format, and workgroup memory */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (v->storage == RSLC_ST_IMAGE)
      {
         pr_s(p, "layout(");
         pr_s(p, pr_image_format(v->type->cols));
         pr_s(p, ") uniform ");
         if (v->quals & RSLC_VQ_READONLY)
            pr_s(p, "readonly ");
         if (v->quals & RSLC_VQ_WRITEONLY)
            pr_s(p, "writeonly ");
         pr_precision(p, v->precision, v->type);
      }
      else if (v->storage == RSLC_ST_SHARED)
         pr_s(p, "shared ");
      else
         continue;
      pr_type(p, v->type);
      pr_c(p, ' ');
      pr_var_name(p, v);
      pr_array_suffix(p, v->type);
      pr_c(p, ';');
      pr_nl(p);
   }
#endif
   for (i = 0; i < pr->ninputs; i++)
      pr_io_decl(p, pr->inputs[i], true);
   for (i = 0; i < pr->noutputs; i++)
      pr_io_decl(p, pr->outputs[i], false);

   pr_globals_and_funcs(p);
   return pr_finish(p, result);
}

/* ---- HLSL ---- */

/* inverse(): the classical adjugate over the determinant, the same
 * text in HLSL and MSL (transposition commutes with inversion, so the
 * spelling of M is immaterial); @pre is the declaration prefix, and
 * @over how a matrix is divided by d, which Metal has no operator for. */
static void pr_inverse_helpers(struct rslc_pr *p, const char *pre, const char *over)
{
   if (p->hl_uses & RSLC_HL_INV2)
   {
      pr_s(p, pre);
      pr_s(p, "float2x2 rslc_inverse2(float2x2 m) { float d = m[0][0] * m[1][1] - m[0][1] * m[1][0];"
            " return float2x2(m[1][1], -m[0][1], -m[1][0], m[0][0])");
      pr_s(p, over);
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_INV3)
   {
      /* the classical adjugate over the determinant; transposition
       * commutes with inversion, so the spelling of M is immaterial */
      pr_s(p, pre);
      pr_s(p, "float3x3 rslc_inverse3(float3x3 m) {");
      pr_nl(p);
      pr_s(p, "   float3 c0 = float3(m[1][1] * m[2][2] - m[2][1] * m[1][2], m[2][1] * m[0][2] - m[0][1] * m[2][2], m[0][1] * m[1][2] - m[1][1] * m[0][2]);");
      pr_nl(p);
      pr_s(p, "   float3 c1 = float3(m[2][0] * m[1][2] - m[1][0] * m[2][2], m[0][0] * m[2][2] - m[2][0] * m[0][2], m[1][0] * m[0][2] - m[0][0] * m[1][2]);");
      pr_nl(p);
      pr_s(p, "   float3 c2 = float3(m[1][0] * m[2][1] - m[2][0] * m[1][1], m[2][0] * m[0][1] - m[0][0] * m[2][1], m[0][0] * m[1][1] - m[1][0] * m[0][1]);");
      pr_nl(p);
      pr_s(p, "   float d = m[0][0] * c0.x + m[1][0] * c0.y + m[2][0] * c0.z;");
      pr_nl(p);
      pr_s(p, "   return float3x3(c0, c1, c2)");
      pr_s(p, over);
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_INV4)
   {
      pr_s(p, pre);
      pr_s(p, "float4x4 rslc_inverse4(float4x4 m) {");
      pr_nl(p);
      pr_s(p, "   float s0 = m[0][0] * m[1][1] - m[1][0] * m[0][1], s1 = m[0][0] * m[1][2] - m[1][0] * m[0][2], s2 = m[0][0] * m[1][3] - m[1][0] * m[0][3];");
      pr_nl(p);
      pr_s(p, "   float s3 = m[0][1] * m[1][2] - m[1][1] * m[0][2], s4 = m[0][1] * m[1][3] - m[1][1] * m[0][3], s5 = m[0][2] * m[1][3] - m[1][2] * m[0][3];");
      pr_nl(p);
      pr_s(p, "   float c5 = m[2][2] * m[3][3] - m[3][2] * m[2][3], c4 = m[2][1] * m[3][3] - m[3][1] * m[2][3], c3 = m[2][1] * m[3][2] - m[3][1] * m[2][2];");
      pr_nl(p);
      pr_s(p, "   float c2 = m[2][0] * m[3][3] - m[3][0] * m[2][3], c1 = m[2][0] * m[3][2] - m[3][0] * m[2][2], c0 = m[2][0] * m[3][1] - m[3][0] * m[2][1];");
      pr_nl(p);
      pr_s(p, "   float d = s0 * c5 - s1 * c4 + s2 * c3 + s3 * c2 - s4 * c1 + s5 * c0;");
      pr_nl(p);
      pr_s(p, "   float4x4 r;");
      pr_nl(p);
      pr_s(p, "   r[0][0] = m[1][1] * c5 - m[1][2] * c4 + m[1][3] * c3; r[0][1] = -m[0][1] * c5 + m[0][2] * c4 - m[0][3] * c3;");
      pr_nl(p);
      pr_s(p, "   r[0][2] = m[3][1] * s5 - m[3][2] * s4 + m[3][3] * s3; r[0][3] = -m[2][1] * s5 + m[2][2] * s4 - m[2][3] * s3;");
      pr_nl(p);
      pr_s(p, "   r[1][0] = -m[1][0] * c5 + m[1][2] * c2 - m[1][3] * c1; r[1][1] = m[0][0] * c5 - m[0][2] * c2 + m[0][3] * c1;");
      pr_nl(p);
      pr_s(p, "   r[1][2] = -m[3][0] * s5 + m[3][2] * s2 - m[3][3] * s1; r[1][3] = m[2][0] * s5 - m[2][2] * s2 + m[2][3] * s1;");
      pr_nl(p);
      pr_s(p, "   r[2][0] = m[1][0] * c4 - m[1][1] * c2 + m[1][3] * c0; r[2][1] = -m[0][0] * c4 + m[0][1] * c2 - m[0][3] * c0;");
      pr_nl(p);
      pr_s(p, "   r[2][2] = m[3][0] * s4 - m[3][1] * s2 + m[3][3] * s0; r[2][3] = -m[2][0] * s4 + m[2][1] * s2 - m[2][3] * s0;");
      pr_nl(p);
      pr_s(p, "   r[3][0] = -m[1][0] * c3 + m[1][1] * c1 - m[1][2] * c0; r[3][1] = m[0][0] * c3 - m[0][1] * c1 + m[0][2] * c0;");
      pr_nl(p);
      pr_s(p, "   r[3][2] = -m[3][0] * s3 + m[3][1] * s1 - m[3][2] * s0; r[3][3] = m[2][0] * s3 - m[2][1] * s1 + m[2][2] * s0;");
      pr_nl(p);
      pr_s(p, "   return r");
      pr_s(p, over);
      pr_nl(p);
   }
}

/* The helper functions the printed code calls. */
static void pr_hlsl_helpers(struct rslc_pr *p)
{
   static const char *const tex[] = { "float4", "int4", "uint4" };
   unsigned k;
   if (p->hl_uses & RSLC_HL_MOD)
   {
      static const char *const vt[] = { "float", "float2", "float3", "float4" };
      for (k = 0; k < 4; k++)
      {
         pr_s(p, vt[k]);
         pr_s(p, " mod(");
         pr_s(p, vt[k]);
         pr_s(p, " x, ");
         pr_s(p, vt[k]);
         pr_s(p, " y) { return x - y * floor(x / y); }");
         pr_nl(p);
      }
   }
   for (k = 0; k < 3; k++)
   {
      if (!(p->hl_uses & (RSLC_HL_SIZE_F << k)))
         continue;
      pr_s(p, "uint2 rslc_size(Texture2D<");
      pr_s(p, tex[k]);
      pr_s(p, "> t, uint lod) { uint2 d; uint l; t.GetDimensions(lod, d.x, d.y, l); return d; }");
      pr_nl(p);
   }
#ifdef RSLC_EXTENDED
   if (p->hl_uses & RSLC_HL_SIZE_X)
   {
      /* every RSLC_EXTENDED kind and base: overloads nothing calls cost nothing */
      for (k = 0; k < 3; k++)
      {
         pr_s(p, "int3 rslc_size_x(Texture2DArray<");
         pr_s(p, tex[k]);
         pr_s(p, "> t, uint lod) { uint3 d; uint l; t.GetDimensions(lod, d.x, d.y, d.z, l); return int3(d); }");
         pr_nl(p);
         pr_s(p, "int3 rslc_size_x(Texture2DMSArray<");
         pr_s(p, tex[k]);
         pr_s(p, "> t) { uint3 d; uint s; t.GetDimensions(d.x, d.y, d.z, s); return int3(d); }");
         pr_nl(p);
         pr_s(p, "int rslc_size_x(Buffer<");
         pr_s(p, tex[k]);
         pr_s(p, "> t) { uint d; t.GetDimensions(d); return int(d); }");
         pr_nl(p);
      }
   }
#endif
   if (p->hl_uses & RSLC_HL_LEVELS)
   {
      /* every base: overloads nothing calls cost nothing */
      for (k = 0; k < 3; k++)
      {
         pr_s(p, "int rslc_levels(Texture2D<");
         pr_s(p, tex[k]);
         pr_s(p, "> t) { uint2 d; uint l; t.GetDimensions(0u, d.x, d.y, l); return int(l); }");
         pr_nl(p);
#ifdef RSLC_EXTENDED
         pr_s(p, "int rslc_levels(Texture2DArray<");
         pr_s(p, tex[k]);
         pr_s(p, "> t) { uint3 d; uint l; t.GetDimensions(0u, d.x, d.y, d.z, l); return int(l); }");
         pr_nl(p);
#endif
      }
   }
   pr_inverse_helpers(p, "", " / d; }");
   if (p->hl_uses & RSLC_HL_PACK_UNORM2)
   {
      pr_s(p, "uint rslc_packUnorm2x16(float2 v) { uint2 i = uint2(round(saturate(v) * 65535.0f)); return i.x | (i.y << 16); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_UNPACK_UNORM2)
   {
      pr_s(p, "float2 rslc_unpackUnorm2x16(uint v) { return float2(v & 0xffffu, v >> 16) / 65535.0f; }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_PACK_SNORM2)
   {
      pr_s(p, "uint rslc_packSnorm2x16(float2 v) { int2 i = int2(round(clamp(v, -1.0f, 1.0f) * 32767.0f)); return (uint(i.x) & 0xffffu) | (uint(i.y) << 16); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_UNPACK_SNORM2)
   {
      pr_s(p, "float2 rslc_unpackSnorm2x16(uint v) { int2 i = int2(int(v << 16) >> 16, int(v) >> 16); return clamp(float2(i) / 32767.0f, -1.0f, 1.0f); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_GATHER)
   {
      /* the texels at their centres, through the sampler: a filter takes
       * nothing of the next one there, and the address mode holds */
      pr_s(p, "float4 rslc_gather(Texture2D<float4> t, SamplerState s, float2 p, int2 o, uint c)\n"
            "{\n"
            "   uint2 u;\n"
            "   t.GetDimensions(u.x, u.y);\n"
            "   float2 z = float2(u);\n"
            "   float2 f = floor(p * z - 0.5f) + float2(o) + 0.5f;\n"
            "   float4 q = float4(f, f + 1.0f) / z.xyxy;\n"
            "   return float4(t.SampleLevel(s, q.xw, 0.0f)[c], t.SampleLevel(s, q.zw, 0.0f)[c],\n"
            "         t.SampleLevel(s, q.zy, 0.0f)[c], t.SampleLevel(s, q.xy, 0.0f)[c]);\n"
            "}");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_PACK_UNORM4)
   {
      pr_s(p, "uint rslc_packUnorm4x8(float4 v) { uint4 i = uint4(round(saturate(v) * 255.0f)); return i.x | (i.y << 8) | (i.z << 16) | (i.w << 24); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_UNPACK_UNORM4)
   {
      pr_s(p, "float4 rslc_unpackUnorm4x8(uint v) { return float4(v & 0xffu, (v >> 8) & 0xffu, (v >> 16) & 0xffu, v >> 24) / 255.0f; }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_PACK_SNORM4)
   {
      pr_s(p, "uint rslc_packSnorm4x8(float4 v) { int4 i = int4(round(clamp(v, -1.0f, 1.0f) * 127.0f)); return (uint(i.x) & 0xffu) | ((uint(i.y) & 0xffu) << 8) | ((uint(i.z) & 0xffu) << 16) | (uint(i.w) << 24); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_UNPACK_SNORM4)
   {
      pr_s(p, "float4 rslc_unpackSnorm4x8(uint v) { int4 i = int4(int(v << 24) >> 24, int(v << 16) >> 24, int(v << 8) >> 24, int(v) >> 24); return clamp(float4(i) / 127.0f, -1.0f, 1.0f); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_PACK_HALF)
   {
      pr_s(p, "uint rslc_packHalf2x16(float2 v) { uint2 h = f32tof16(v); return h.x | (h.y << 16); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_UNPACK_HALF)
   {
      pr_s(p, "float2 rslc_unpackHalf2x16(uint v) { return f16tof32(uint2(v & 0xffffu, v >> 16)); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_BFE_U)
   {
      pr_s(p, "uint rslc_bfe_u(uint v, int off, int bits) { return bits == 0 ? 0u : bits == 32 ? v : (v >> uint(off)) & ((1u << uint(bits)) - 1u); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_BFE_I)
   {
      pr_s(p, "int rslc_bfe_i(int v, int off, int bits) { return bits == 0 ? 0 : bits == 32 ? v : (v << uint(32 - off - bits)) >> uint(32 - bits); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_BFI)
   {
      pr_s(p, "uint rslc_bfi(uint base, uint ins, int off, int bits) { uint m = bits == 32 ? 0xffffffffu : ((1u << uint(bits)) - 1u) << uint(off); return (base & ~m) | ((ins << uint(off)) & m); }");
      pr_nl(p);
   }
}

/* The HLSL semantic of an interface variable. */
static void pr_hlsl_semantic(struct rslc_pr *p, const struct rslc_var *v, bool is_in)
{
   bool fragment = p->c->stage == RSLC_STAGE_FRAGMENT;
   if (v->storage == RSLC_ST_BUILTIN)
   {
      switch (v->builtin)
      {
         case RSLC_BI_POSITION:
         case RSLC_BI_FRAGCOORD:     pr_s(p, "SV_Position"); return;
         case RSLC_BI_FRAGDEPTH:
            pr_s(p, p->version < 50 || p->c->prog.depth_mode == RSLC_DEPTH_ANY ? "SV_Depth"
                  : p->c->prog.depth_mode == RSLC_DEPTH_GREATER ? "SV_DepthGreaterEqual" : "SV_DepthLessEqual");
            return;
         case RSLC_BI_VERTEXINDEX:   pr_s(p, "SV_VertexID"); return;
         case RSLC_BI_INSTANCEINDEX: pr_s(p, "SV_InstanceID"); return;
         case RSLC_BI_FRONTFACING:   pr_s(p, "SV_IsFrontFace"); return;
         case RSLC_BI_SAMPLEID:      pr_s(p, "SV_SampleIndex"); return;
#ifdef RSLC_EXTENDED
         case RSLC_BI_LAYER:         pr_s(p, "SV_RenderTargetArrayIndex"); return;
         case RSLC_BI_GLOBALINVOCATIONID:   pr_s(p, "SV_DispatchThreadID"); return;
         case RSLC_BI_LOCALINVOCATIONID:    pr_s(p, "SV_GroupThreadID"); return;
         case RSLC_BI_WORKGROUPID:          pr_s(p, "SV_GroupID"); return;
         case RSLC_BI_LOCALINVOCATIONINDEX: pr_s(p, "SV_GroupIndex"); return;
#endif
         default: return;
      }
   }
   if (fragment && !is_in)
      pr_s(p, "SV_Target");
   else
      pr_s(p, "TEXCOORD");
   /* the second blend source of a dual-source pair is the next target */
   pr_u(p, (v->location == RSLC_UNSET ? 0 : v->location) + v->index);
}

#ifdef RSLC_EXTENDED
static bool pr_hlsl_is_distance(const struct rslc_var *v);
static void pr_hlsl_ioblock_field_name(struct rslc_pr *p, const struct rslc_type *bt, uint32_t k);
#endif

/* One field of the stage's input or output struct. */
/* The next of @vars by location after @prev, NULL for the first.  Direct3D
 * joins two stages register to register, in the order each declares its
 * varyings: only their locations are the same in both. */
const struct rslc_var *rslc_io_next(struct rslc_var *const *vars, uint32_t n,
      const struct rslc_var *prev)
{
   const struct rslc_var *best = NULL;
   uint32_t i;
   for (i = 0; i < n; i++)
   {
      const struct rslc_var *v = vars[i];
      if (     (!prev || v->location > prev->location
                  || (v->location == prev->location && v->id > prev->id))
            && (!best || v->location < best->location
                  || (v->location == best->location && v->id < best->id)))
         best = v;
   }
   return best;
}

static bool pr_hlsl_builtin_in(const struct rslc_var *v, bool *in_struct);

/* Whether a pixel shader leaves @v out of its inputs: it reads neither
 * that nor any later one.  The vertex shader may not write it, which
 * Direct3D 12 refuses.  One before an input that is read, or before the
 * position, keeps those where they are. */
static bool pr_hlsl_in_unread(struct rslc_pr *p, const struct rslc_var *v)
{
   const struct rslc_prog *pr = &p->c->prog;
   uint32_t i;
   if (p->c->stage != RSLC_STAGE_FRAGMENT)
      return false;
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *o = pr->vars[i];
      bool in_struct;
      if (!o->global || !p->used[i])
         continue;
      if (o->storage == RSLC_ST_IN ? o->location >= v->location
            : (o->storage == RSLC_ST_BUILTIN && pr_hlsl_builtin_in(o, &in_struct)))
         return false;
   }
   return true;
}

static void pr_hlsl_io_field(struct rslc_pr *p, const struct rslc_var *v, bool is_in)
{
   bool fragment = p->c->stage == RSLC_STAGE_FRAGMENT;
   bool builtin  = v->storage == RSLC_ST_BUILTIN;
#ifdef RSLC_EXTENDED
   /* a vertex attribute is not interpolated: it takes no modifier */
   if (p->c->stage == RSLC_STAGE_VERTEX && is_in)
      builtin = true;
   /* an in / out block: a field per member, one location each from the
    * block's, as SPIRV-Cross lays them out */
   if (v->quals & RSLC_VQ_IOBLOCK)
   {
      const struct rslc_type *bt = v->type;
      uint32_t loc = v->location == RSLC_UNSET ? 0 : v->location;
      uint32_t k;
      for (k = 0; k < bt->nfields; k++)
      {
         const struct rslc_field *f = &bt->fields[k];
         pr_nl(p);
         if (!(fragment && !is_in))
         {
            if (f->interp == RSLC_INTERP_FLAT || pr_type_is_integer(f->type))
               pr_s(p, "nointerpolation ");
            else if (f->interp == RSLC_INTERP_NOPERSPECTIVE)
               pr_s(p, "noperspective ");
            if (f->quals & RSLC_VQ_CENTROID)
               pr_s(p, "centroid ");
            if (f->quals & RSLC_VQ_SAMPLE)
               pr_s(p, "sample ");
         }
         pr_type(p, f->type);
         pr_c(p, ' ');
         pr_hlsl_ioblock_field_name(p, bt, k);
         pr_s(p, " : TEXCOORD");
         pr_u(p, loc + k);
         pr_c(p, ';');
      }
      return;
   }
   if (pr_hlsl_is_distance(v))
   {
      unsigned n = v->type->array_len;
      pr_nl(p);
      pr_s(p, "float");
      if (n > 1)
         pr_u(p, n);
      pr_c(p, ' ');
      pr_var_name(p, v);
      pr_s(p, v->builtin == RSLC_BI_CLIPDISTANCE ? "0 : SV_ClipDistance0;" : "0 : SV_CullDistance0;");
      return;
   }
#endif
   pr_nl(p);
   if (!builtin && !(fragment && !is_in))
   {
      if (v->interp == RSLC_INTERP_FLAT || pr_type_is_integer(v->type))
         pr_s(p, "nointerpolation ");
      else if (v->interp == RSLC_INTERP_NOPERSPECTIVE)
         pr_s(p, "noperspective ");
      if (v->quals & RSLC_VQ_CENTROID)
         pr_s(p, "centroid ");
      if (v->quals & RSLC_VQ_SAMPLE)
         pr_s(p, "sample ");
   }
   if (builtin && RSLC_BI_IS_UINT_IN(v->builtin))
      pr_s(p, "uint");
   else
      pr_type(p, v->type);
   pr_c(p, ' ');
   pr_var_name(p, v);
   pr_array_suffix(p, v->type);
   pr_s(p, " : ");
   pr_hlsl_semantic(p, v, is_in);
   pr_c(p, ';');
}

/* Whether a builtin variable is carried by the stage's input (true)
 * or output struct; gl_PointSize is neither. */
static bool pr_hlsl_builtin_in(const struct rslc_var *v, bool *in_struct)
{
   *in_struct = true;
   switch (v->builtin)
   {
      case RSLC_BI_FRAGCOORD:
      case RSLC_BI_VERTEXINDEX:
      case RSLC_BI_INSTANCEINDEX:
      case RSLC_BI_FRONTFACING:
      case RSLC_BI_SAMPLEID:
#ifdef RSLC_EXTENDED
      case RSLC_BI_LAYER:
      case RSLC_BI_GLOBALINVOCATIONID:
      case RSLC_BI_LOCALINVOCATIONID:
      case RSLC_BI_WORKGROUPID:
      case RSLC_BI_LOCALINVOCATIONINDEX:
#endif
         return true;
      case RSLC_BI_POSITION:
      case RSLC_BI_FRAGDEPTH:
#ifdef RSLC_EXTENDED
      case RSLC_BI_CLIPDISTANCE:
      case RSLC_BI_CULLDISTANCE:
#endif
         return false;
      default:
         *in_struct = false;
         return false;
   }
}

#ifdef RSLC_EXTENDED
/* gl_ClipDistance / gl_CullDistance travel as one floatN with an
 * SV_ClipDistance0 / SV_CullDistance0 semantic. */
static bool pr_hlsl_is_distance(const struct rslc_var *v)
{
   return v->storage == RSLC_ST_BUILTIN
      && (v->builtin == RSLC_BI_CLIPDISTANCE || v->builtin == RSLC_BI_CULLDISTANCE);
}

/* The field an in / out block member travels in: Block_member. */
static void pr_hlsl_ioblock_field_name(struct rslc_pr *p, const struct rslc_type *bt, uint32_t k)
{
   pr_ident(p, bt->name);
   pr_c(p, '_');
   pr_ident(p, bt->fields[k].name);
}

/* Copies an in / out block between its static and the stage struct,
 * member by member. */
static void pr_hlsl_ioblock_copy(struct rslc_pr *p, const struct rslc_var *v, bool is_in)
{
   const struct rslc_type *bt = v->type;
   uint32_t k;
   for (k = 0; k < bt->nfields; k++)
   {
      pr_nl(p);
      if (is_in)
      {
         pr_var_name(p, v);
         pr_c(p, '.');
         pr_ident(p, bt->fields[k].name);
         pr_s(p, " = stage_input.");
         pr_hlsl_ioblock_field_name(p, bt, k);
      }
      else
      {
         pr_s(p, "stage_output.");
         pr_hlsl_ioblock_field_name(p, bt, k);
         pr_s(p, " = ");
         pr_var_name(p, v);
         pr_c(p, '.');
         pr_ident(p, bt->fields[k].name);
      }
      pr_c(p, ';');
   }
}
#endif

#ifdef RSLC_EXTENDED
/* Whether a struct packs the same in a cbuffer as under std140: it
 * does when every member is a four-wide vector or an array or struct
 * of them, which neither rule can pack tighter. */
static bool pr_hlsl_struct_packs_alike(const struct rslc_type *t)
{
   uint32_t i;
   while (t->kind == RSLC_TY_ARRAY)
      t = t->elem;
   if (t->kind == RSLC_TY_VEC)
      return t->rows == 4 && t->base != RSLC_BASE_BOOL;
   if (t->kind != RSLC_TY_STRUCT || !t->nfields)
      return false;
   for (i = 0; i < t->nfields; i++)
      if (!pr_hlsl_struct_packs_alike(t->fields[i].type))
         return false;
   return true;
}
#endif

static void pr_hlsl_cbuffer(struct rslc_pr *p, unsigned idx)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[idx];
   bool std140 = b->push ? b->std140 : true;
   uint32_t i;
   pr_s(p, "cbuffer ");
   pr_s(p, b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO"));
   /* the uniform block is slot 0 and the push block slot 1, as the
    * D3D filter chains bind them */
#ifdef RSLC_EXTENDED
   /* an emulator's blocks sit at the bindings it gave them */
   if (!b->push && (idx >= 2 || b->binding != RSLC_UNSET))
   {
      pr_s(p, " : register(b");
      pr_u(p, b->binding == RSLC_UNSET ? 0 : b->binding);
      pr_c(p, ')');
   }
   else
#endif
   pr_s(p, b->push ? " : register(b1)" : " : register(b0)");
   pr_nl(p);
   pr_c(p, '{');
   p->indent++;
   for (i = 0; i < b->type->nfields; i++)
   {
      const struct rslc_field *f = &b->type->fields[i];
      const struct rslc_type  *t = f->type;
      uint32_t off = rslc_layout_field_offset(b->type, i, std140);
      /* HLSL packs array elements and matrix columns at 16 bytes; a
       * std430 push member with a tighter stride has no cbuffer form */
      if ((t->kind == RSLC_TY_ARRAY || t->kind == RSLC_TY_MAT) && !std140)
      {
         const struct rslc_type *bt = t;
         while (bt->kind == RSLC_TY_ARRAY)
            bt = bt->elem;
         if (bt->kind == RSLC_TY_SCALAR || bt->rows < 3)
         {
            rslc_err(p->c, "hlsl: std430 member stride", f->name->str, f->line);
            p->ok = false;
            return;
         }
      }
      if ((t->kind == RSLC_TY_STRUCT || (t->kind == RSLC_TY_ARRAY && t->elem->kind == RSLC_TY_STRUCT))
#ifdef RSLC_EXTENDED
            && !(std140 && pr_hlsl_struct_packs_alike(t))
#endif
         )
      {
         rslc_err(p->c, "hlsl: struct block member", f->name->str, f->line);
         p->ok = false;
         return;
      }
      pr_nl(p);
      if (t->kind == RSLC_TY_MAT || (t->kind == RSLC_TY_ARRAY && t->elem->kind == RSLC_TY_MAT))
         pr_s(p, "row_major ");
      pr_type(p, t);
      pr_c(p, ' ');
      pr_hlsl_member(p, idx, i);
      pr_array_suffix(p, t);
      pr_s(p, " : packoffset(c");
      pr_u(p, off / 16);
      if (off % 16)
      {
         pr_c(p, '.');
         pr_c(p, "xyzw"[(off % 16) / 4]);
      }
      pr_s(p, ");");
   }
   p->indent--;
   pr_nl(p);
   pr_s(p, "};");
   pr_nl(p);
}

/* HLSL: a local constant array or struct goes to file scope as a
 * static const, named after its variable: an initialiser list inside a
 * function is what some HLSL compilers get wrong, and a constant is
 * the same anywhere. */
static void pr_hlsl_lift(struct rslc_pr *p, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t i, cnt;
   if (!node || !p->ok)
      return;
   n = rslc_node_at(p->c, node);
   switch (n->op)
   {
      case RSLC_OP_DECL:
      {
         const struct rslc_var *v = p->c->prog.vars[n->a];
         if (!v->global && v->storage == RSLC_ST_CONST && v->init
               && pr_is_aggregate(v->type) && pr_node_is_const(p, v->init))
         {
            p->lifted[v->id] = 1;
            pr_s(p, "static ");
            pr_decl(p, v, true);
            pr_c(p, ';');
            pr_nl(p);
         }
         return;
      }
      case RSLC_OP_BLOCK:
      case RSLC_OP_SWITCH:
         cnt = n->b ? rslc_list_len(p->c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            pr_hlsl_lift(p, rslc_list_item(p->c, n->b, i));
         return;
      case RSLC_OP_FOR:
         pr_hlsl_lift(p, rslc_list_item(p->c, n->b, 3));
         return;
      case RSLC_OP_IF:
         pr_hlsl_lift(p, n->b);
         pr_hlsl_lift(p, n->c);
         return;
      case RSLC_OP_WHILE:
         pr_hlsl_lift(p, n->b);
         return;
      case RSLC_OP_DO:
         pr_hlsl_lift(p, n->a);
         return;
      default:
         return;
   }
}

static bool pr_hlsl(struct rslc_pr *p, struct rslc_result *result)
{
   struct rslc_ctx        *c  = p->c;
   const struct rslc_prog *pr = &c->prog;
   const struct rslc_var *io = NULL;
   unsigned nin = 0, nout = 0;
   uint32_t i;

#ifdef RSLC_EXTENDED
   if (pr_vertex_layer(p))
   {
      rslc_err(c, "hlsl: gl_Layer is written by a geometry stage alone", NULL, 0);
      return false;
   }
#endif
   if ((p->hl_uses & RSLC_HL_LOOP) && c->stage == RSLC_STAGE_FRAGMENT)
      pr_s(p, "#if RSLC_RETRY > 1\n"
            "#define RSLC_SAMPLE SampleLevel\n"
            "#define RSLC_SAMPLE_BIAS SampleLevel\n"
            "#define RSLC_LEVEL , 0.0f\n"
            "#else\n"
            "#define RSLC_SAMPLE Sample\n"
            "#define RSLC_SAMPLE_BIAS SampleBias\n"
            "#define RSLC_LEVEL\n"
            "#endif\n");
   for (i = 0; i < pr->nstructs; i++)
   {
      const struct rslc_type *t = pr->structs[i];
      bool is_block = false;
      unsigned k;
      for (k = 0; k < RSLC_MAX_BLOCKS; k++)
         if (pr->has_block[k] && pr->blocks[k].type == t)
            is_block = true;
      if (!is_block && t->name)
      {
         pr_struct(p, t, NULL);
         if (p->hl_uses & RSLC_HL_SELECT)
         {
            pr_ident(p, t->name);
            pr_s(p, " rslc_select(bool c, ");
            pr_ident(p, t->name);
            pr_s(p, " a, ");
            pr_ident(p, t->name);
            pr_s(p, " b) { if (c) return a; return b; }");
            pr_nl(p);
         }
      }
   }

   /* constants first, in declaration order so each may name the ones
    * before it: the globals, then the local arrays and structs lifted
    * out of their functions, which is the one place every HLSL
    * compiler takes an initialiser list */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (v->global && v->storage == RSLC_ST_CONST && p->used[i] && v->init
            && pr_node_is_const(p, v->init))
      {
         p->lifted[i] = 1;
         pr_decl(p, v, true);
         pr_c(p, ';');
         pr_nl(p);
      }
   }
   for (i = 1; i < pr->nfuncs; i++)
      if (p->reach[i] && pr->funcs[i]->body)
         pr_hlsl_lift(p, pr->funcs[i]->body);

   pr_hlsl_helpers(p);
   for (i = 0; i < RSLC_MAX_BLOCKS; i++)
      if (pr->has_block[i])
      {
#ifdef RSLC_EXTENDED
         if (pr->blocks[i].buffer)
         {
            pr_hlsl_buffer_decl(p, i);
            continue;
         }
#endif
         pr_hlsl_cbuffer(p, i);
      }

   for (i = 0; i < pr->nsamplers; i++)
   {
      const struct rslc_var *v = pr->samplers[i];
      pr_type(p, v->type);
      pr_c(p, ' ');
      pr_var_name(p, v);
      pr_array_suffix(p, v->type);
      pr_s(p, " : register(t");
      pr_u(p, v->binding == RSLC_UNSET ? 0 : v->binding);
      pr_s(p, ");");
      pr_nl(p);
#ifdef RSLC_EXTENDED
      /* a buffer and a multisampled image are only loaded from */
      if (v->type->kind == RSLC_TY_SAMPLERBUFFER || v->type->kind == RSLC_TY_SAMPLER2DMSARRAY
            || (v->type->kind == RSLC_TY_ARRAY && (v->type->elem->kind == RSLC_TY_SAMPLERBUFFER
                  || v->type->elem->kind == RSLC_TY_SAMPLER2DMSARRAY)))
         continue;
#endif
      pr_s(p, "SamplerState _");
      pr_var_name(p, v);
      pr_s(p, "_sampler");
      pr_array_suffix(p, v->type);
      pr_s(p, " : register(s");
      pr_u(p, v->binding == RSLC_UNSET ? 0 : v->binding);
      pr_s(p, ");");
      pr_nl(p);
   }

#ifdef RSLC_EXTENDED
   /* an in / out block's struct, for the static that holds it */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      uint32_t k;
      bool seen = false;
      if (!v->global || !(v->quals & RSLC_VQ_IOBLOCK))
         continue;
      for (k = 1; k < i; k++)
         if ((pr->vars[k]->quals & RSLC_VQ_IOBLOCK) && pr->vars[k]->global
               && pr->vars[k]->type->name == v->type->name)
            seen = true;
      if (!seen)
         pr_struct(p, v->type, NULL);
   }
#endif
#ifdef RSLC_EXTENDED
   /* storage images at u<binding>, workgroup memory as groupshared */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (v->storage == RSLC_ST_IMAGE)
      {
         pr_type(p, v->type);
         pr_c(p, ' ');
         pr_var_name(p, v);
         pr_s(p, " : register(u");
         pr_u(p, v->binding == RSLC_UNSET ? 0 : v->binding);
         pr_s(p, ");");
         pr_nl(p);
      }
      else if (v->storage == RSLC_ST_SHARED)
      {
         pr_s(p, "groupshared ");
         pr_type(p, v->type);
         pr_c(p, ' ');
         pr_var_name(p, v);
         pr_array_suffix(p, v->type);
         pr_c(p, ';');
         pr_nl(p);
      }
   }
#endif
   /* the interface as statics the body reads and writes; the wrapper
    * main copies them from and to the stage structs */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      bool in_struct;
      if (!v->global)
         continue;
      if (v->storage != RSLC_ST_IN && v->storage != RSLC_ST_OUT && v->storage != RSLC_ST_BUILTIN)
         continue;
      if (v->storage == RSLC_ST_BUILTIN && !p->used[i])
         continue;
      if (v->storage == RSLC_ST_IN)
      {
         if (!pr_hlsl_in_unread(p, v))
            nin++;
      }
      else if (v->storage == RSLC_ST_OUT)
         nout++;
      else if (pr_hlsl_builtin_in(v, &in_struct))
         nin++;
      else if (in_struct)
         nout++;
      pr_s(p, "static ");
      pr_type(p, v->type);
      pr_c(p, ' ');
      pr_var_name(p, v);
      pr_array_suffix(p, v->type);
      pr_c(p, ';');
      pr_nl(p);
   }
   if (nin)
   {
      pr_s(p, "struct rslc_in");
      pr_nl(p);
      pr_c(p, '{');
      p->indent++;
      while ((io = rslc_io_next(pr->inputs, pr->ninputs, io)))
         if (!pr_hlsl_in_unread(p, io))
            pr_hlsl_io_field(p, io, true);
      for (i = 1; i < pr->nvars; i++)
      {
         const struct rslc_var *v = pr->vars[i];
         bool in_struct;
         if (v->global && v->storage == RSLC_ST_BUILTIN && p->used[i] && pr_hlsl_builtin_in(v, &in_struct))
            pr_hlsl_io_field(p, v, true);
      }
      p->indent--;
      pr_nl(p);
      pr_s(p, "};");
      pr_nl(p);
   }
   if (nout)
   {
      pr_s(p, "struct rslc_out");
      pr_nl(p);
      pr_c(p, '{');
      p->indent++;
      while ((io = rslc_io_next(pr->outputs, pr->noutputs, io)))
         pr_hlsl_io_field(p, io, false);
      for (i = 1; i < pr->nvars; i++)
      {
         const struct rslc_var *v = pr->vars[i];
         bool in_struct;
         if (v->global && v->storage == RSLC_ST_BUILTIN && p->used[i]
               && !pr_hlsl_builtin_in(v, &in_struct) && in_struct)
            pr_hlsl_io_field(p, v, false);
      }
      p->indent--;
      pr_nl(p);
      pr_s(p, "};");
      pr_nl(p);
   }

   pr_globals_and_funcs(p);

   /* the entry point around rslc_main */
   if (p->c->prog.early_fragment_tests)
   {
      pr_s(p, "[earlydepthstencil]");
      pr_nl(p);
   }
#ifdef RSLC_EXTENDED
   if (p->c->stage == RSLC_STAGE_COMPUTE)
   {
      unsigned k;
      pr_s(p, "[numthreads(");
      for (k = 0; k < 3; k++)
      {
         if (k)
            pr_s(p, ", ");
         pr_u(p, pr->cs_local[k] ? pr->cs_local[k] : 1);
      }
      pr_s(p, ")]");
      pr_nl(p);
   }
#endif
   pr_s(p, nout ? "rslc_out main(" : "void main(");
   if (nin)
      pr_s(p, "rslc_in stage_input");
   pr_c(p, ')');
   pr_nl(p);
   pr_c(p, '{');
   p->indent++;
   if (nout)
   {
      pr_nl(p);
      pr_s(p, "rslc_out stage_output;");
   }
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      bool in_struct;
      if (!v->global || (v->storage == RSLC_ST_BUILTIN && !p->used[i]))
         continue;
      if (v->storage == RSLC_ST_IN && pr_hlsl_in_unread(p, v))
         continue;
#ifdef RSLC_EXTENDED
      if (v->storage == RSLC_ST_IN && (v->quals & RSLC_VQ_IOBLOCK))
      {
         pr_hlsl_ioblock_copy(p, v, true);
         continue;
      }
#endif
      if (v->storage == RSLC_ST_IN
            || (v->storage == RSLC_ST_BUILTIN && pr_hlsl_builtin_in(v, &in_struct)))
      {
         pr_nl(p);
         pr_var_name(p, v);
         pr_s(p, " = ");
         if (v->storage == RSLC_ST_BUILTIN
               && RSLC_BI_IS_UINT_IN(v->builtin))
            pr_s(p, "int(stage_input.");
         else
            pr_s(p, "stage_input.");
         pr_var_name(p, v);
         if (v->storage == RSLC_ST_BUILTIN
               && RSLC_BI_IS_UINT_IN(v->builtin))
            pr_c(p, ')');
         pr_c(p, ';');
         if (v->storage == RSLC_ST_BUILTIN && v->builtin == RSLC_BI_FRAGCOORD)
         {
            /* SV_Position.w is w; gl_FragCoord.w is 1 / w */
            pr_nl(p);
            pr_s(p, "gl_FragCoord.w = 1.0f / gl_FragCoord.w;");
         }
      }
   }
   pr_nl(p);
   pr_s(p, "rslc_main();");
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      bool in_struct;
      if (!v->global || (v->storage == RSLC_ST_BUILTIN && !p->used[i]))
         continue;
#ifdef RSLC_EXTENDED
      if (v->storage == RSLC_ST_OUT && (v->quals & RSLC_VQ_IOBLOCK))
      {
         pr_hlsl_ioblock_copy(p, v, false);
         continue;
      }
      if (pr_hlsl_is_distance(v))
      {
         unsigned n = v->type->array_len, k;
         for (k = 0; k < n; k++)
         {
            pr_nl(p);
            pr_s(p, "stage_output.");
            pr_var_name(p, v);
            pr_c(p, '0');
            if (n > 1)
            {
               pr_c(p, '.');
               pr_c(p, "xyzw"[k]);
            }
            pr_s(p, " = ");
            pr_var_name(p, v);
            pr_c(p, '[');
            pr_u(p, k);
            pr_s(p, "];");
         }
         continue;
      }
#endif
      if (v->storage == RSLC_ST_OUT
            || (v->storage == RSLC_ST_BUILTIN && !pr_hlsl_builtin_in(v, &in_struct) && in_struct))
      {
         pr_nl(p);
         pr_s(p, "stage_output.");
         pr_var_name(p, v);
         pr_s(p, " = ");
         pr_var_name(p, v);
         pr_c(p, ';');
      }
   }
   if (nout)
   {
      pr_nl(p);
      pr_s(p, "return stage_output;");
   }
   p->indent--;
   pr_nl(p);
   pr_c(p, '}');
   pr_nl(p);
   return pr_finish(p, result);
}

/* ---- MSL ---- */

static void pr_msl_helpers(struct rslc_pr *p)
{
   static const char *const tex[] = { "float", "int", "uint" };
   unsigned k;
   if (p->hl_uses & RSLC_HL_MOD)
   {
      pr_s(p, "template<typename Tx, typename Ty> " RSLC_MSL_FN "Tx mod(Tx x, Ty y) { return x - y * floor(x / y); }");
      pr_nl(p);
   }
   for (k = 0; k < 3; k++)
   {
      if (!(p->hl_uses & (RSLC_HL_SIZE_F << k)))
         continue;
      pr_s(p, RSLC_MSL_FN "int2 rslc_size(texture2d<");
      pr_s(p, tex[k]);
      pr_s(p, "> t, uint lod) { return int2(t.get_width(lod), t.get_height(lod)); }");
      pr_nl(p);
   }
   for (k = 2; k <= 4; k++)
   {
      char n = (char)('0' + k);
      unsigned c;
      if (!(p->hl_uses & (RSLC_HL_CMUL2 << (k - 2))))
         continue;
      pr_s(p, RSLC_MSL_FN "float");
      pr_c(p, n);
      pr_c(p, 'x');
      pr_c(p, n);
      pr_s(p, " rslc_cmul(float");
      pr_c(p, n);
      pr_c(p, 'x');
      pr_c(p, n);
      pr_s(p, " a, float");
      pr_c(p, n);
      pr_c(p, 'x');
      pr_c(p, n);
      pr_s(p, " b) { return float");
      pr_c(p, n);
      pr_c(p, 'x');
      pr_c(p, n);
      pr_c(p, '(');
      for (c = 0; c < k; c++)
      {
         if (c)
            pr_s(p, ", ");
         pr_s(p, "a[");
         pr_u(p, c);
         pr_s(p, "] * b[");
         pr_u(p, c);
         pr_c(p, ']');
      }
      pr_s(p, "); }");
      pr_nl(p);
   }
   pr_inverse_helpers(p, RSLC_MSL_FN, " * (1.0f / d); }");
   /* no bits are 0, and put in change nothing: Metal's own functions are
    * undefined there on a Mac, and so is all that is computed from them */
   if (p->hl_uses & (RSLC_HL_BFE_I | RSLC_HL_BFE_U))
   {
      pr_s(p, "template<typename T> " RSLC_MSL_FN "T rslc_extract_bits(T v, int o, int n) { return n == 0 ? T(0) : extract_bits(v, uint(o), uint(n)); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_BFI)
   {
      pr_s(p, "template<typename T> " RSLC_MSL_FN "T rslc_insert_bits(T v, T w, int o, int n) { return n == 0 ? v : insert_bits(v, w, uint(o), uint(n)); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_FINDLSB)
   {
      pr_s(p, "template<typename T> " RSLC_MSL_FN "T rslc_findlsb(T v) { return select(T(ctz(v)), T(-1), v == T(0)); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_FINDMSB_U)
   {
      pr_s(p, "template<typename T> " RSLC_MSL_FN "T rslc_findmsb(T v) { return select(T(31) - T(clz(v)), T(-1), v == T(0)); }");
      pr_nl(p);
   }
   if (p->hl_uses & RSLC_HL_FINDMSB_I)
   {
      /* a negative number's highest zero bit */
      pr_s(p, "template<typename T> " RSLC_MSL_FN "T rslc_findmsb(T v) { T w = select(v, ~v, v < T(0)); return select(T(31) - T(clz(w)), T(-1), w == T(0)); }");
      pr_nl(p);
   }
}

/* The natural alignment and size of a block member's MSL type, with
 * vec3 packed when the next member sits in its tail. */
static bool pr_msl_member(struct rslc_pr *p, const struct rslc_type *t, bool packed,
      bool std140, uint32_t *align, uint32_t *size)
{
   switch (t->kind)
   {
      case RSLC_TY_SCALAR:
#ifndef RSLC_EXTENDED
         if (t->base == RSLC_BASE_BOOL)
            return false;   /* 1 byte here, 4 in the block */
#endif
         /* RSLC_EXTENDED: a bool is held as a uint, as the block lays it */
         *align = *size = 4;
         return true;
      case RSLC_TY_VEC:
         if (t->rows == 3 && packed)
         {
            *align = 4;
            *size  = 12;
         }
         else
         {
            *align = t->rows == 2 ? 8 : 16;
            *size  = t->rows == 2 ? 8 : 16;
         }
         return true;
      case RSLC_TY_MAT:
         *align = t->rows == 2 ? 8 : 16;
         *size  = *align * t->cols;
         return !(std140 && t->rows == 2);   /* std140 pads mat2 columns to 16 */
      case RSLC_TY_ARRAY:
      {
         uint32_t ea, es;
         if (!pr_msl_member(p, t->elem, false, std140, &ea, &es))
            return false;
         if (std140 && ea < 16)
            return false;   /* std140 pads elements to 16, MSL does not */
#ifdef RSLC_EXTENDED
         {
            /* the element stride must be the block's */
            uint32_t a, sz, st;
            rslc_layout_of_type(t, std140, &a, &sz, &st);
            if ((es + ea - 1) / ea * ea != st)
               return false;
         }
         /* a storage buffer's unsized last member: one element here */
         *align = ea;
         *size  = es * (t->array_len ? t->array_len : 1);
         return true;
#else
         *align = ea;
         *size  = es * t->array_len;
         return true;
#endif
      }
#ifdef RSLC_EXTENDED
      case RSLC_TY_STRUCT:
      {
         /* a struct whose members sit where the block's layout puts them */
         uint32_t i, cur = 0, maxa = 4, a, sz, st;
         for (i = 0; i < t->nfields; i++)
         {
            uint32_t fa, fs, at;
            /* a struct prints its bools as bool, one byte */
            if (t->fields[i].type->base == RSLC_BASE_BOOL
                  || !pr_msl_member(p, t->fields[i].type, false, std140, &fa, &fs))
               return false;
            at = (cur + fa - 1) / fa * fa;
            if (at != rslc_layout_field_offset(t, i, std140))
               return false;
            cur = at + fs;
            if (fa > maxa)
               maxa = fa;
         }
         rslc_layout_of_type(t, std140, &a, &sz, &st);
         *align = maxa;
         *size  = (cur + maxa - 1) / maxa * maxa;
         return *size == sz;
      }
#endif
      default:
         return false;
   }
}

/* A block as a struct whose members sit at the block's offsets. */
static void pr_msl_block(struct rslc_pr *p, unsigned idx)
{
   const struct rslc_blockdecl *b = &p->c->prog.blocks[idx];
#ifdef RSLC_EXTENDED
   bool std140 = b->push || b->buffer ? b->std140 : true;
#else
   bool std140 = b->push ? b->std140 : true;
#endif
   uint32_t i, cur = 0, npad = 0;
   pr_s(p, "struct ");
   pr_s(p, b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO"));
   pr_nl(p);
   pr_c(p, '{');
   p->indent++;
   for (i = 0; i < b->type->nfields; i++)
   {
      const struct rslc_field *f = &b->type->fields[i];
      uint32_t off  = rslc_layout_field_offset(b->type, i, std140);
      uint32_t next = i + 1 < b->type->nfields
         ? rslc_layout_field_offset(b->type, i + 1, std140) : off + 16;
      bool packed   = f->type->kind == RSLC_TY_VEC && f->type->rows == 3 && next < off + 16;
      uint32_t align, size, at;
      if (!pr_msl_member(p, f->type, packed, std140, &align, &size))
      {
         rslc_err(p->c, "msl: block member layout", f->name->str, f->line);
         p->ok = false;
         return;
      }
      at = (cur + align - 1) / align * align;
      if (at > off)
      {
         rslc_err(p->c, "msl: block member offset", f->name->str, f->line);
         p->ok = false;
         return;
      }
      if (at < off)
      {
         pr_nl(p);
         pr_s(p, "char _pad");
         pr_u(p, npad++);
         pr_c(p, '[');
         pr_u(p, off - at);
         pr_s(p, "];");
      }
      pr_nl(p);
      if (packed)
         pr_s(p, "packed_float3");
#ifdef RSLC_EXTENDED
      else if (f->type->base == RSLC_BASE_BOOL
            && (f->type->kind == RSLC_TY_SCALAR || f->type->kind == RSLC_TY_VEC))
      {
         pr_s(p, "uint");
         if (f->type->kind == RSLC_TY_VEC)
            pr_u(p, f->type->rows);
      }
      else if (f->type->kind == RSLC_TY_ARRAY && !f->type->array_len)
      {
         /* an unsized last member, as SPIRV-Cross declares it */
         pr_type(p, f->type->elem);
         pr_c(p, ' ');
         pr_ident(p, f->name);
         pr_s(p, "[1];");
         cur = off + size;
         continue;
      }
#endif
      else
         pr_type(p, f->type);
      pr_c(p, ' ');
      pr_ident(p, f->name);
      pr_c(p, ';');
      cur = off + size;
   }
   p->indent--;
   pr_nl(p);
   pr_s(p, "};");
   pr_nl(p);
}

/* Metal takes only scalars and vectors in the stage structs: an array,
 * matrix or struct goes in one member per element, column or field
 * (v_0, v_1 ... v_field), at consecutive locations, as the GLSL
 * locations of their parts count. */
#define PR_MSL_IO_DECL 0
#define PR_MSL_IO_IN   1
#define PR_MSL_IO_OUT  2

static bool pr_msl_io_flat(const struct rslc_type *t)
{
   return t->kind == RSLC_TY_SCALAR || t->kind == RSLC_TY_VEC;
}

static void pr_msl_io_leaf(struct rslc_pr *p, const struct rslc_var *v,
      const struct rslc_type *t, bool is_in, uint32_t loc);

static void pr_msl_io_walk(struct rslc_pr *p, const struct rslc_var *v,
      const struct rslc_type *t, bool is_in, int mode, uint32_t *loc,
      char *suf, size_t suf_len, char *acc, size_t acc_len)
{
   uint32_t i, n;
   if (pr_msl_io_flat(t))
   {
      pr_nl(p);
      if (mode == PR_MSL_IO_DECL)
      {
         pr_type(p, t);
         pr_c(p, ' ');
         pr_var_name(p, v);
         pr_s(p, suf);
         pr_msl_io_leaf(p, v, t, is_in, *loc);
      }
      else if (mode == PR_MSL_IO_IN)
      {
         pr_var_name(p, v);
         pr_s(p, acc);
         pr_s(p, " = in.");
         pr_var_name(p, v);
         pr_s(p, suf);
         pr_c(p, ';');
      }
      else
      {
         pr_s(p, "out.");
         pr_var_name(p, v);
         pr_s(p, suf);
         pr_s(p, " = ");
         pr_var_name(p, v);
         pr_s(p, acc);
         pr_c(p, ';');
      }
      (*loc)++;
      return;
   }
   n = t->kind == RSLC_TY_MAT ? t->cols
      : t->kind == RSLC_TY_ARRAY ? t->array_len
      : t->kind == RSLC_TY_STRUCT ? t->nfields : 0;
   for (i = 0; i < n; i++)
   {
      size_t sl = strlen(suf), al = strlen(acc);
      const struct rslc_type *et;
      if (t->kind == RSLC_TY_STRUCT)
      {
         const char *fn = t->fields[i].name ? t->fields[i].name->str : "_";
         const char *rn = t->fields[i].name && pr_name_reserved(p, t->fields[i].name) ? "_" : "";
         et = t->fields[i].type;
         if (sl + strlen(fn) + 3 >= suf_len || al + strlen(fn) + 3 >= acc_len)
            break;
         sprintf(suf + sl, "_%s%s", fn, rn);
         sprintf(acc + al, ".%s%s", fn, rn);
      }
      else
      {
         et = t->kind == RSLC_TY_MAT
            ? rslc_type_basic(p->c, RSLC_TY_VEC, (enum rslc_base)t->base, t->rows, 1)
            : t->elem;
         if (sl + 12 >= suf_len || al + 13 >= acc_len)
            break;
         sprintf(suf + sl, "_%u", (unsigned)i);
         sprintf(acc + al, "[%u]", (unsigned)i);
      }
      if (et)
         pr_msl_io_walk(p, v, et, is_in, mode, loc, suf, suf_len, acc, acc_len);
      suf[sl] = '\0';
      acc[al] = '\0';
   }
}

static void pr_msl_io(struct rslc_pr *p, const struct rslc_var *v, bool is_in, int mode)
{
   char     suf[256], acc[256];
   uint32_t loc = v->location == RSLC_UNSET ? 0 : v->location;
   suf[0] = acc[0] = '\0';
   pr_msl_io_walk(p, v, v->type, is_in, mode, &loc, suf, sizeof(suf), acc, sizeof(acc));
}

/* [[attribute(n)]], [[user(locnN)]], [[color(n)]] and the builtins. */
static void pr_msl_io_field(struct rslc_pr *p, const struct rslc_var *v, bool is_in)
{
   if (v->storage != RSLC_ST_BUILTIN && !pr_msl_io_flat(v->type))
   {
      pr_msl_io(p, v, is_in, PR_MSL_IO_DECL);
      return;
   }
   pr_nl(p);
   if (PR_IS_LAYER_OUT(v))
      pr_s(p, "uint");
   else
      pr_type(p, v->type);
   pr_c(p, ' ');
   pr_var_name(p, v);
   pr_msl_io_leaf(p, v, v->type, is_in,
         v->location == RSLC_UNSET ? 0 : v->location);
}

static void pr_msl_io_leaf(struct rslc_pr *p, const struct rslc_var *v,
      const struct rslc_type *t, bool is_in, uint32_t loc)
{
   bool fragment = p->c->stage == RSLC_STAGE_FRAGMENT;
   pr_s(p, " [[");
   if (v->storage == RSLC_ST_BUILTIN)
   {
      switch (v->builtin)
      {
         case RSLC_BI_POSITION:  pr_s(p, "position"); break;
         case RSLC_BI_POINTSIZE: pr_s(p, "point_size"); break;
#ifdef RSLC_EXTENDED
         case RSLC_BI_LAYER:     pr_s(p, "render_target_array_index"); break;
#endif
         case RSLC_BI_FRAGDEPTH:
            pr_s(p, p->c->prog.depth_mode == RSLC_DEPTH_ANY ? "depth(any)"
                  : p->c->prog.depth_mode == RSLC_DEPTH_GREATER ? "depth(greater)" : "depth(less)");
            break;
         default: break;
      }
   }
   else if (!fragment && is_in)
   {
      pr_s(p, "attribute(");
      pr_u(p, loc);
      pr_c(p, ')');
   }
   else if (fragment && !is_in)
   {
      pr_s(p, "color(");
      pr_u(p, loc);
      pr_c(p, ')');
#ifdef RSLC_EXTENDED
      if (v->index || p->msl_dual)   /* a dual-source pair names both */
#else
      if (v->index)
#endif
      {
         pr_s(p, ", index(");
         pr_u(p, v->index);
         pr_c(p, ')');
      }
   }
   else
   {
      pr_s(p, "user(locn");
      pr_u(p, loc);
      pr_c(p, ')');
      if (fragment)
      {
         if (v->interp == RSLC_INTERP_FLAT || pr_type_is_integer(t))
            pr_s(p, ", flat");
         else if (v->interp == RSLC_INTERP_NOPERSPECTIVE)
            pr_s(p, ", center_no_perspective");
         else if (v->quals & RSLC_VQ_SAMPLE)
            pr_s(p, ", sample_perspective");
         else if (v->quals & RSLC_VQ_CENTROID)
            pr_s(p, ", centroid_perspective");
      }
   }
   pr_s(p, "]];");
}

#ifdef RSLC_EXTENDED
#define PR_MSL_IS_DISTANCE(v) ((v)->storage == RSLC_ST_BUILTIN \
      && ((v)->builtin == RSLC_BI_CLIPDISTANCE || (v)->builtin == RSLC_BI_CULLDISTANCE))
#else
#define PR_MSL_IS_DISTANCE(v) 0
#endif

static bool pr_msl(struct rslc_pr *p, struct rslc_result *result)
{
   struct rslc_ctx        *c  = p->c;
   const struct rslc_prog *pr = &c->prog;
   const uint8_t *menv;
   bool fragment = c->stage == RSLC_STAGE_FRAGMENT;
   bool first;
   unsigned nin = 0, nout = 0;
   uint32_t i;

   if (!pr_msl_env_build(p))
      return false;
   menv = p->fenv + pr->main_fn->id * p->envn;

   pr_s(p, "#include <metal_stdlib>");
   pr_nl(p);
   pr_s(p, "#include <simd/simd.h>");
   pr_nl(p);
   pr_s(p, "using namespace metal;");
   pr_nl(p);
   pr_msl_helpers(p);

   for (i = 0; i < pr->nstructs; i++)
   {
      const struct rslc_type *t = pr->structs[i];
      bool is_block = false;
      unsigned k;
      for (k = 0; k < RSLC_MAX_BLOCKS; k++)
         if (pr->has_block[k] && pr->blocks[k].type == t)
            is_block = true;
      if (!is_block && t->name)
         pr_struct(p, t, NULL);
   }
   for (i = 0; i < RSLC_MAX_BLOCKS; i++)
      if (pr->has_block[i])
         pr_msl_block(p, i);
#ifdef RSLC_EXTENDED
   /* two blocks the stage uses may not share a Metal buffer index */
   {
      uint32_t k, j;
      for (k = 0; k < RSLC_MAX_BLOCKS; k++)
         for (j = k + 1; j < RSLC_MAX_BLOCKS; j++)
         {
            const struct rslc_blockdecl *a = &pr->blocks[k], *b = &pr->blocks[j];
            uint32_t ia, ib;
            if (!pr->has_block[k] || !pr->has_block[j]
                  || !menv[pr->nvars + k] || !menv[pr->nvars + j])
               continue;
            ia = a->binding != RSLC_UNSET ? a->binding : a->push ? 1 : 0;
            ib = b->binding != RSLC_UNSET ? b->binding : b->push ? 1 : 0;
            if (ia == ib)
            {
               rslc_err(p->c, "msl: two blocks at one buffer index",
                     b->type->name ? b->type->name->str : NULL, b->line);
               return false;
            }
         }
   }
#endif

#ifdef RSLC_EXTENDED
   /* only the inputs the stage reads, as SPIRV-Cross keeps them: Metal
    * wants a vertex descriptor entry for every attribute declared */
   for (i = 0; i < pr->ninputs; i++)
      if (menv[pr->inputs[i]->id])
         nin++;
   for (i = 0; i < pr->noutputs; i++)
      if (pr->outputs[i]->index)
         p->msl_dual = true;
#else
   for (i = 0; i < pr->ninputs; i++)
      nin++;
#endif
   for (i = 0; i < pr->noutputs; i++)
      nout++;
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!v->global || v->storage != RSLC_ST_BUILTIN || !p->used[i])
         continue;
      if (v->builtin == RSLC_BI_POSITION || v->builtin == RSLC_BI_POINTSIZE
            || v->builtin == RSLC_BI_FRAGDEPTH || PR_MSL_IS_DISTANCE(v) || PR_IS_LAYER_OUT(v))
         nout++;
   }
   if (nin)
   {
      pr_s(p, "struct main0_in");
      pr_nl(p);
      pr_c(p, '{');
      p->indent++;
      for (i = 0; i < pr->ninputs; i++)
#ifdef RSLC_EXTENDED
         if (menv[pr->inputs[i]->id])
#endif
         pr_msl_io_field(p, pr->inputs[i], true);
      p->indent--;
      pr_nl(p);
      pr_s(p, "};");
      pr_nl(p);
   }
   if (nout)
   {
      pr_s(p, "struct main0_out");
      pr_nl(p);
      pr_c(p, '{');
      p->indent++;
      for (i = 0; i < pr->noutputs; i++)
         pr_msl_io_field(p, pr->outputs[i], false);
      for (i = 1; i < pr->nvars; i++)
      {
         const struct rslc_var *v = pr->vars[i];
         if (v->global && v->storage == RSLC_ST_BUILTIN && p->used[i]
               && (v->builtin == RSLC_BI_POSITION || v->builtin == RSLC_BI_POINTSIZE
                  || v->builtin == RSLC_BI_FRAGDEPTH || PR_IS_LAYER_OUT(v)))
            pr_msl_io_field(p, v, false);
#ifdef RSLC_EXTENDED
         /* the distances as Metal takes them, and each as a varying, as
          * SPIRV-Cross writes them */
         if (v->global && p->used[i] && PR_MSL_IS_DISTANCE(v))
         {
            unsigned k, n = v->type->array_len;
            bool clip = v->builtin == RSLC_BI_CLIPDISTANCE;
            pr_nl(p);
            pr_s(p, "float ");
            pr_var_name(p, v);
            pr_s(p, clip ? " [[clip_distance]] [" : " [[cull_distance]] [");
            pr_u(p, n);
            pr_s(p, "];");
            for (k = 0; k < n; k++)
            {
               pr_nl(p);
               pr_s(p, "float ");
               pr_var_name(p, v);
               pr_c(p, '_');
               pr_u(p, k);
               pr_s(p, clip ? " [[user(clip" : " [[user(cull");
               pr_u(p, k);
               pr_s(p, ")]];");
            }
         }
#endif
      }
      p->indent--;
      pr_nl(p);
      pr_s(p, "};");
      pr_nl(p);
   }

   pr_globals_and_funcs(p);
   pr_msl_rename(p, NULL);

   /* the entry point: the stage structs, every block and sampler at
    * its binding, the builtins used */
   if (fragment && p->c->prog.early_fragment_tests)
      pr_s(p, "[[early_fragment_tests]] ");
#ifdef RSLC_EXTENDED
   if (c->stage == RSLC_STAGE_COMPUTE)
      pr_s(p, "kernel ");
   else
#endif
   pr_s(p, fragment ? "fragment " : "vertex ");
   pr_s(p, nout ? "main0_out main0(" : "void main0(");
   first = true;
   if (nin)
   {
      pr_s(p, "main0_in in [[stage_in]]");
      first = false;
   }
   for (i = 0; i < RSLC_MAX_BLOCKS; i++)
   {
      const struct rslc_blockdecl *b;
      if (!pr->has_block[i])
         continue;
      b = &pr->blocks[i];
#ifdef RSLC_EXTENDED
      if (b->binding != RSLC_UNSET && !menv[pr->nvars + i])
         continue;   /* unused: left out, as SPIRV-Cross leaves it */
#endif
      if (!first)
         pr_s(p, ", ");
      first = false;
#ifdef RSLC_EXTENDED
      /* an emulator's blocks and buffers at the buffer index it gave them */
      if (b->binding != RSLC_UNSET)
      {
         pr_msl_block_ref(p, i);
         pr_s(p, pr_msl_instance(p, i));
         pr_s(p, " [[buffer(");
         pr_u(p, b->binding);
         pr_s(p, ")]]");
         continue;
      }
#endif
      pr_s(p, "constant ");
      pr_s(p, b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO"));
      pr_s(p, "& ");
      pr_s(p, pr_msl_instance(p, i));
      /* the uniform block is buffer 0 and the push block buffer 1, as
       * the Metal filter chain binds them */
      pr_s(p, b->push ? " [[buffer(1)]]" : " [[buffer(0)]]");
   }
   for (i = 0; i < pr->nsamplers; i++)
   {
      const struct rslc_var *v = pr->samplers[i];
      uint32_t binding = v->binding == RSLC_UNSET ? 0 : v->binding;
#ifdef RSLC_EXTENDED
      if (v->binding != RSLC_UNSET && !menv[v->id])
         continue;
#endif
      if (!first)
         pr_s(p, ", ");
      first = false;
      pr_type(p, v->type);
      pr_c(p, ' ');
      pr_var_name(p, v);
      pr_s(p, " [[texture(");
      pr_u(p, binding);
#ifdef RSLC_EXTENDED
      /* a buffer and a multisampled image are only read: no sampler */
      if (v->type->kind == RSLC_TY_SAMPLERBUFFER || v->type->kind == RSLC_TY_SAMPLER2DMSARRAY)
      {
         pr_s(p, ")]]");
         continue;
      }
      if (v->type->kind == RSLC_TY_ARRAY)
      {
         pr_s(p, ")]], array<sampler, ");
         pr_u(p, v->type->array_len);
         pr_s(p, "> ");
         pr_var_name(p, v);
         pr_s(p, "Smplr [[sampler(");
         pr_u(p, binding);
         pr_s(p, ")]]");
         continue;
      }
#endif
      pr_s(p, ")]], sampler ");
      pr_var_name(p, v);
      pr_s(p, "Smplr [[sampler(");
      pr_u(p, binding);
      pr_s(p, ")]]");
   }
#ifdef RSLC_EXTENDED
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (v->storage != RSLC_ST_IMAGE || !menv[i])
         continue;
      if (!first)
         pr_s(p, ", ");
      first = false;
      pr_type(p, v->type);
      pr_c(p, ' ');
      pr_var_name(p, v);
      pr_s(p, " [[texture(");
      pr_u(p, pr_msl_index(v->binding));
      pr_s(p, ")]]");
   }
   /* an input attachment is the colour attachment's value on entry */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (v->storage != RSLC_ST_SUBPASS || !menv[i])
         continue;
      if (!first)
         pr_s(p, ", ");
      first = false;
      pr_s(p, "float4 ");
      pr_var_name(p, v);
      pr_s(p, " [[color(");
      pr_u(p, v->member);
      pr_s(p, ")]]");
   }
#endif
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      const char *attr;
      if (!v->global || v->storage != RSLC_ST_BUILTIN || !p->used[i] || PR_IS_LAYER_OUT(v))
         continue;
      switch (v->builtin)
      {
         case RSLC_BI_FRAGCOORD:     attr = "float4 gl_FragCoord [[position]]"; break;
         case RSLC_BI_FRONTFACING:   attr = "bool gl_FrontFacing [[front_facing]]"; break;
         case RSLC_BI_VERTEXINDEX:   attr = "uint gl_VertexIndex_in [[vertex_id]]"; break;
         case RSLC_BI_INSTANCEINDEX: attr = "uint gl_InstanceIndex_in [[instance_id]]"; break;
         case RSLC_BI_SAMPLEID:      attr = "uint gl_SampleID_in [[sample_id]]"; break;
#ifdef RSLC_EXTENDED
         case RSLC_BI_LAYER:         attr = "uint gl_Layer_in [[render_target_array_index]]"; break;
         case RSLC_BI_GLOBALINVOCATIONID:
            attr = "uint3 gl_GlobalInvocationID [[thread_position_in_grid]]"; break;
         case RSLC_BI_LOCALINVOCATIONID:
            attr = "uint3 gl_LocalInvocationID [[thread_position_in_threadgroup]]"; break;
         case RSLC_BI_WORKGROUPID:
            attr = "uint3 gl_WorkGroupID [[threadgroup_position_in_grid]]"; break;
         case RSLC_BI_NUMWORKGROUPS:
            attr = "uint3 gl_NumWorkGroups [[threadgroups_per_grid]]"; break;
         case RSLC_BI_LOCALINVOCATIONINDEX:
            attr = "uint gl_LocalInvocationIndex [[thread_index_in_threadgroup]]"; break;
#endif
         default: continue;
      }
      if (!first)
         pr_s(p, ", ");
      first = false;
      pr_s(p, attr);
   }
   pr_c(p, ')');
   pr_nl(p);
   pr_c(p, '{');
   p->indent++;
   if (nout)
   {
      pr_nl(p);
      pr_s(p, "main0_out out = {};");
   }
   /* what rslc_main and the functions it calls take by reference */
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!menv[i])
         continue;
      switch (v->storage)
      {
         case RSLC_ST_IN:
            pr_nl(p);
            pr_type(p, v->type);
            pr_c(p, ' ');
            pr_var_name(p, v);
            if (!pr_msl_io_flat(v->type))
            {
               pr_s(p, " = {};");
               pr_msl_io(p, v, true, PR_MSL_IO_IN);
               break;
            }
            pr_s(p, " = in.");
            pr_var_name(p, v);
            pr_c(p, ';');
            break;
         case RSLC_ST_OUT:
            pr_nl(p);
            pr_type(p, v->type);
            pr_c(p, ' ');
            pr_var_name(p, v);
            pr_s(p, " = {};");
            break;
         case RSLC_ST_BUILTIN:
            if (RSLC_BI_IS_UINT_IN(v->builtin) && !PR_IS_LAYER_OUT(v))
            {
               pr_nl(p);
               pr_s(p, "int ");
               pr_var_name(p, v);
               pr_s(p, " = int(");
               pr_var_name(p, v);
               pr_s(p, "_in);");
            }
            else if (v->builtin == RSLC_BI_POSITION || v->builtin == RSLC_BI_POINTSIZE
                  || v->builtin == RSLC_BI_FRAGDEPTH || PR_MSL_IS_DISTANCE(v)
                  || PR_IS_LAYER_OUT(v))
            {
               pr_nl(p);
               pr_type(p, v->type);
               pr_c(p, ' ');
               pr_var_name(p, v);
               pr_s(p, " = {};");
            }
            break;
#ifdef RSLC_EXTENDED
         case RSLC_ST_SHARED:
            /* workgroup memory lives in the kernel's scope */
            pr_nl(p);
            pr_s(p, "threadgroup ");
            pr_msl_shared_decl(p, v, false);
            pr_c(p, ';');
            break;
#endif
         case RSLC_ST_GLOBAL:
            pr_nl(p);
            pr_type(p, v->type);
            pr_c(p, ' ');
            pr_var_name(p, v);
            if (v->init)
            {
               pr_s(p, " = ");
               pr_expr(p, v->init, PR_PREC_ASSIGN);
            }
            else
               pr_s(p, " = {}");
            pr_c(p, ';');
            break;
         default:
            break;
      }
   }
   pr_nl(p);
   pr_s(p, "rslc_main(");
   first = true;
   pr_msl_env(p, pr->main_fn, false, &first);
   pr_s(p, ");");
   for (i = 0; i < pr->noutputs; i++)
   {
      const struct rslc_var *v = pr->outputs[i];
      if (!menv[v->id])
         continue;
      if (!pr_msl_io_flat(v->type))
      {
         pr_msl_io(p, v, false, PR_MSL_IO_OUT);
         continue;
      }
      pr_nl(p);
      pr_s(p, "out.");
      pr_var_name(p, v);
      pr_s(p, " = ");
      pr_var_name(p, v);
      pr_c(p, ';');
   }
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!menv[i] || v->storage != RSLC_ST_BUILTIN)
         continue;
#ifdef RSLC_EXTENDED
      if (PR_MSL_IS_DISTANCE(v))
      {
         unsigned k;
         for (k = 0; k < v->type->array_len; k++)
         {
            pr_nl(p);
            pr_s(p, "out.");
            pr_var_name(p, v);
            pr_c(p, '[');
            pr_u(p, k);
            pr_s(p, "] = ");
            pr_var_name(p, v);
            pr_c(p, '[');
            pr_u(p, k);
            pr_s(p, "];");
            pr_nl(p);
            pr_s(p, "out.");
            pr_var_name(p, v);
            pr_c(p, '_');
            pr_u(p, k);
            pr_s(p, " = ");
            pr_var_name(p, v);
            pr_c(p, '[');
            pr_u(p, k);
            pr_s(p, "];");
         }
         continue;
      }
#endif
      if (v->builtin != RSLC_BI_POSITION && v->builtin != RSLC_BI_POINTSIZE
            && v->builtin != RSLC_BI_FRAGDEPTH && !PR_IS_LAYER_OUT(v))
         continue;
      pr_nl(p);
      pr_s(p, "out.");
      pr_var_name(p, v);
      pr_s(p, " = ");
      pr_var_name(p, v);
      pr_c(p, ';');
   }
   if (nout)
   {
      pr_nl(p);
      pr_s(p, "return out;");
   }
   p->indent--;
   pr_nl(p);
   pr_c(p, '}');
   pr_nl(p);
   return pr_finish(p, result);
}

bool rslc_emit_text(struct rslc_ctx *c, struct rslc_result *result)
{
   struct rslc_pr *p = (struct rslc_pr*)rslc_arena_zalloc(c, sizeof(*p));
   const struct rslc_prog *pr = &c->prog;
   size_t   hint;
   unsigned k;

   if (!p)
      return false;
   if (!pr->main_fn)
   {
      rslc_err(c, "no main() in stage", NULL, 0);
      return false;
   }
   p->c       = c;
   p->names   = c->opts->names;
   p->version = c->opts->version;
   p->es      = c->opts->es;
   p->ok      = true;
   p->reach   = (uint8_t*)rslc_arena_zalloc(c, pr->nfuncs + 1);
   p->used    = (uint8_t*)rslc_arena_zalloc(c, pr->nvars + 1);
   p->lifted  = (uint8_t*)rslc_arena_zalloc(c, pr->nvars + 1);
   p->renamed = (uint8_t*)rslc_arena_zalloc(c, pr->nvars + 1);
   p->symfn   = (uint8_t*)rslc_arena_zalloc(c, c->nsyms + 1);
   if (!p->reach || !p->used || !p->lifted || !p->renamed || !p->symfn)
      return false;
   for (k = 1; k < pr->nfuncs; k++)
      if (pr->funcs[k]->name)
         p->symfn[pr->funcs[k]->name->index] = 1;
   rslc_reach_funcs(c, p->reach);
   for (k = 0; k < RSLC_MAX_BLOCKS; k++)
      if (pr->has_block[k])
      {
         p->active[k] = (uint8_t*)rslc_arena_zalloc(c, pr->blocks[k].type->nfields
               ? pr->blocks[k].type->nfields : 1);
         if (!p->active[k])
            return false;
      }

   switch (c->opts->dst)
   {
      case RSLC_DST_GLSL:
      case RSLC_DST_GLSL_ES:
      case RSLC_DST_GLSL_CAFE:
         if (c->opts->dst == RSLC_DST_GLSL_ES)
            p->es = true;
         if (c->opts->dst == RSLC_DST_GLSL_CAFE)
         {
            p->cafe    = true;
            p->version = 150;
         }
         if (!p->version)
            p->version = p->es ? 300 : 330;
         break;
      case RSLC_DST_HLSL:
         p->hlsl = true;
         if (!p->version)
            p->version = 50;
         break;
      case RSLC_DST_MSL:
         p->msl = true;
         break;
      default:
         rslc_err(c, "this printer is not implemented", NULL, 0);
         return false;
   }

   p->flat_arrays = !p->hlsl && !p->msl && p->version < (p->es ? 310u : 430u);

   /* what the reachable code reads and uses, before anything prints */
   for (k = 1; k < pr->nfuncs; k++)
      if (p->reach[k] && pr->funcs[k]->body)
         pr_mark_members(p, pr->funcs[k]->body);
   for (k = 1; k < pr->nvars; k++)
      if (pr->vars[k]->global && pr->vars[k]->init)
         pr_mark_members(p, pr->vars[k]->init);

#ifdef RSLC_EXTENDED
   /* HLSL and MSL have no form of the clip and cull distances or of
    * in / out blocks yet */
   if ((p->hlsl || p->msl) && c->stage == RSLC_STAGE_GEOMETRY)
   {
      rslc_err(c, p->hlsl ? "hlsl: no geometry stage yet" : "msl: no geometry stage", NULL, 0);
      return false;
   }
   /* subgroup operations have no form in HLSL's shader models here,
    * which have no helper invocation either */
   if (p->hlsl && pr->subgroup)
   {
      rslc_err(c, "hlsl: no form of subgroup operations", NULL, 0);
      return false;
   }
   if (p->hlsl)
      for (k = 1; k < pr->nvars; k++)
         if (pr->vars[k]->storage == RSLC_ST_BUILTIN && p->used[k]
               && pr->vars[k]->builtin == RSLC_BI_HELPERINVOCATION)
         {
            rslc_err(c, "hlsl: no form of gl_HelperInvocation", NULL, 0);
            return false;
         }
   /* an input attachment has a form in MSL, and in GLSL where the caller
    * names the framebuffer fetch extension */
   if (!p->msl && !p->hlsl && c->opts->fb_fetch != RSLC_FB_FETCH_NONE)
   {
      for (k = 1; k < pr->nvars; k++)
         if (pr->vars[k]->storage == RSLC_ST_SUBPASS && !pr_fb_fetch_output(p, pr->vars[k]))
         {
            rslc_err(c, "glsl: no colour output for the input attachment", NULL,
                  pr->vars[k]->line);
            return false;
         }
   }
   else if (!p->msl)
      for (k = 1; k < pr->nvars; k++)
         if (pr->vars[k]->storage == RSLC_ST_SUBPASS)
         {
            rslc_err(c, p->hlsl ? "hlsl: no form of subpassInput" : "glsl: no form of subpassInput",
                  NULL, pr->vars[k]->line);
            return false;
         }
   if (p->es)
      for (k = 1; k < pr->nvars; k++)
      {
         const struct rslc_var *v = pr->vars[k];
         if (v->storage == RSLC_ST_IMAGE &&
               (v->type->cols == RSLC_IMGFMT_R8 || v->type->cols == RSLC_IMGFMT_RG8))
         {
            rslc_err(c, "glsl es: no r8 or rg8 storage image format", NULL, v->line);
            return false;
         }
      }
   if (p->hlsl && c->stage == RSLC_STAGE_COMPUTE)
   {
      uint32_t k;
      if (p->version < 50)
      {
         rslc_err(c, "hlsl: a compute stage needs shader model 5", NULL, 0);
         return false;
      }
      for (k = 1; k < pr->nvars; k++)
      {
         const struct rslc_var *v = pr->vars[k];
         if (v->storage == RSLC_ST_BUILTIN && v->builtin == RSLC_BI_NUMWORKGROUPS && p->used[k])
         {
            rslc_err(c, "hlsl: no form of gl_NumWorkGroups", NULL, 0);
            return false;
         }
         if (v->storage == RSLC_ST_IMAGE && v->type->cols != RSLC_IMGFMT_RGBA32F
               && v->type->cols != RSLC_IMGFMT_RGBA16F && v->type->cols != RSLC_IMGFMT_RGBA8
               && v->type->cols != RSLC_IMGFMT_RGBA32I && v->type->cols != RSLC_IMGFMT_RGBA16I
               && v->type->cols != RSLC_IMGFMT_RGBA8I && v->type->cols != RSLC_IMGFMT_RGBA32UI
               && v->type->cols != RSLC_IMGFMT_RGBA16UI && v->type->cols != RSLC_IMGFMT_RGBA8UI)
         {
            rslc_err(c, "hlsl: only four-component storage images", NULL, v->line);
            return false;
         }
      }
   }
   /* HLSL carries each in one SV_ClipDistance0 / SV_CullDistance0 */
   if (p->hlsl && (c->prog.clip_n > 4 || c->prog.cull_n > 4))
   {
      rslc_err(c, "hlsl: more than four clip or cull distances", NULL, 0);
      return false;
   }
   if (p->hlsl || p->msl)
   {
      bool     ioblock = false, wide = false;
      uint32_t k, f;
      for (k = 0; k < c->prog.ninputs + c->prog.noutputs; k++)
      {
         const struct rslc_var *v = k < c->prog.ninputs ? c->prog.inputs[k]
            : c->prog.outputs[k - c->prog.ninputs];
         if (!(v->quals & RSLC_VQ_IOBLOCK))
            continue;
         ioblock = true;
         /* HLSL gives each member one location: a member that takes
          * more has no form there yet */
         for (f = 0; f < v->type->nfields; f++)
            if (v->type->fields[f].type->kind != RSLC_TY_SCALAR
                  && v->type->fields[f].type->kind != RSLC_TY_VEC)
               wide = true;
      }
      if (ioblock && (p->msl || wide))
      {
         rslc_err(c, p->hlsl ? "hlsl: an in / out block member wider than one location"
               : "msl: no form of an in / out block", NULL, 0);
         return false;
      }
   }
#endif
   /* most stages print to under four bytes a token */
   hint = (size_t)c->ntoks * 4;
   if (hint < 4096)
      hint = 4096;
   if (!(c->opts->text_only ? rslc_pbuf_init(c, &p->out, 0, hint)
            : rslc_blob_begin(c, &p->out, hint, p->active, p->used)))
      return false;
   if (!(p->hlsl ? pr_hlsl(p, result) : p->msl ? pr_msl(p, result) : pr_glsl(p, result)))
   {
      if (!c->failed)
         rslc_err(c, "print failed", NULL, 0);
      rslc_pbuf_free(c, &p->out);
      return false;
   }
   return true;
}

/* ---- frame-rectangle remap (opts.remap) ---- */

/* The stage's reads of the named samplers become calls of helpers
 * parsed from GLSL this writes for the pass's sampling, which read the
 * rectangle as gfx/drivers_shader/slang_rect.c's rewrite of a SPIR-V
 * module does, operation for operation; a function the frame is passed
 * to is written again for each way it is.  The rectangle's three vec4s
 * go after what the named block holds (or into a block of their own),
 * at the first multiple of 16 at or past opts.remap->offset. */

#define RSLC_RM_MAX_SPECS 256

struct rslc_rm_spec
{
   uint32_t fid;     /* the function as parsed */
   uint32_t mask;    /* its parameters that are the frame */
   uint32_t clone;   /* the function written for it; fid for mask 0 */
};

struct rslc_rm_colour_call
{
   const struct rslc_type *args[8];
   int32_t offset[2];
   unsigned bfn, nargs;
};

struct rslc_rm;
static uint32_t rslc_rm_helper(struct rslc_rm *r, unsigned bfn, unsigned nargs,
      const struct rslc_type *sampler, const struct rslc_node *node);

struct rslc_rm
{
   struct rslc_ctx          *c;
   const struct rslc_remap  *rm;
   uint8_t                  *frame;     /* by var id: the frame */
   uint32_t                 *vmap;      /* by var id, while a clone is copied */
   struct rslc_rm_spec      *specs;
   uint32_t                  nspecs;
   uint32_t                  nvars0;    /* vars before cloning */
   bool                      fail;
   bool                      touched;
   struct rslc_rm_colour_call *colours;
   unsigned                  ncolours;
};

/* Whether a read of the frame, of builtin n->a with @nargs arguments,
 * has a helper: the builtin's name prefixed and its parameters.  Only
 * fetches and the size read an integer frame. */
static bool rslc_rm_supported(const struct rslc_rm *r, const struct rslc_node *n,
      unsigned nargs, const struct rslc_type *sampler)
{
   const struct rslc_remap *rm   = r->rm;
   const struct rslc_type  *vec4 = rslc_type_basic(r->c, RSLC_TY_VEC,
         (enum rslc_base)sampler->base, 4, 1);
   bool lin_ok = rm->colour || !rm->linear
      || rm->wrap == RSLC_REMAP_WRAP_EDGE || rm->wrap == RSLC_REMAP_WRAP_BORDER;
   if (rm->planar)
   {
      struct rslc_cval level;
      if (sampler->kind != RSLC_TY_SAMPLER2D || sampler->base != RSLC_BASE_FLOAT
            || rm->wrap != RSLC_REMAP_WRAP_EDGE) return false;
      if (n->a == RSLC_BFN_TEXTURE) return nargs == 2 && n->type == vec4;
      if ((n->a != RSLC_BFN_TEXELFETCH && n->a != RSLC_BFN_TEXTURESIZE)
            || nargs != (n->a == RSLC_BFN_TEXELFETCH ? 3u : 2u)) return false;
      memset(&level, 0, sizeof(level));
      return rslc_const_eval(r->c, rslc_list_item(r->c, n->b, nargs - 1), &level)
         && level.v[0] == 0;
   }

   if (     sampler->base != RSLC_BASE_FLOAT
         && n->a != RSLC_BFN_TEXELFETCH && n->a != RSLC_BFN_TEXELFETCHOFFSET
         && n->a != RSLC_BFN_TEXTURESIZE)
      return false;
   if (rm->colour)
      return nargs <= 8 && sampler->base == RSLC_BASE_FLOAT
         && (n->type == vec4 || n->a == RSLC_BFN_TEXTURESIZE
            || n->a == RSLC_BFN_TEXTUREQUERYLOD || n->a == RSLC_BFN_TEXTUREQUERYLEVELS);
   switch (n->a)
   {
      case RSLC_BFN_TEXTURE:
         return (nargs == 2 || nargs == 3) && n->type == vec4 && lin_ok;
      case RSLC_BFN_TEXTURELOD:
         return nargs == 3 && n->type == vec4 && lin_ok;
      case RSLC_BFN_TEXTUREOFFSET:
         return (nargs == 3 || nargs == 4) && n->type == vec4 && lin_ok;
      case RSLC_BFN_TEXTURELODOFFSET:
      case RSLC_BFN_TEXTUREGRAD:
         return nargs == 4 && n->type == vec4 && lin_ok;
      case RSLC_BFN_TEXTUREGRADOFFSET:
         return nargs == 5 && n->type == vec4 && lin_ok;
      case RSLC_BFN_TEXTUREGATHER:
         return (nargs == 2 || nargs == 3) && n->type == vec4;
      case RSLC_BFN_TEXTUREGATHEROFFSET:
         return (nargs == 3 || nargs == 4) && n->type == vec4;
      case RSLC_BFN_TEXELFETCH:
         return nargs == 3 && n->type == vec4;
      case RSLC_BFN_TEXELFETCHOFFSET:
         return nargs == 4 && n->type == vec4;
      case RSLC_BFN_TEXTURESIZE:
         return nargs == 2;
      default:
         break;
   }
   return false;
}

static bool rslc_rm_is_frame(const struct rslc_rm *r, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(r->c, node);
   return n->op == RSLC_OP_VAR && r->frame[n->a];
}

/* The spec for @fid called with the frame for @mask, added when new. */
static struct rslc_rm_spec *rslc_rm_spec(struct rslc_rm *r, uint32_t fid,
      uint32_t mask)
{
   uint32_t i;
   for (i = 0; i < r->nspecs; i++)
      if (r->specs[i].fid == fid && r->specs[i].mask == mask)
         return &r->specs[i];
   if (r->nspecs >= RSLC_RM_MAX_SPECS)
   {
      r->fail = true;
      return NULL;
   }
   r->specs[r->nspecs].fid   = fid;
   r->specs[r->nspecs].mask  = mask;
   r->specs[r->nspecs].clone = fid;
   return &r->specs[r->nspecs++];
}

/* Which arguments of a call are the frame. */
static uint32_t rslc_rm_mask(struct rslc_rm *r, const struct rslc_node *n)
{
   struct rslc_ctx *c   = r->c;
   uint32_t         cnt = n->b ? rslc_list_len(c, n->b) : 0;
   uint32_t         i, mask = 0;
   for (i = 0; i < cnt; i++)
      if (rslc_rm_is_frame(r, rslc_list_item(c, n->b, i)))
      {
         if (i >= 32)
            r->fail = true;
         else
            mask |= 1u << i;
      }
   return mask;
}

/* Walks @node: with @apply, rewrites the frame's reads and calls;
 * without, only finds whether it can and what it calls how. */
static void rslc_rm_walk(struct rslc_rm *r, uint32_t node, bool apply)
{
   struct rslc_ctx  *c = r->c;
   struct rslc_node *n;
   uint32_t          i, cnt;
   if (!node || r->fail)
      return;
   n = rslc_node_at(c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
         return;
      case RSLC_OP_VAR:
         /* the frame anywhere but a read or a call */
         if (r->frame[n->a])
            r->fail = true;
         return;
      case RSLC_OP_DECL:
         rslc_rm_walk(r, c->prog.vars[n->a]->init, apply);
         return;
      case RSLC_OP_MEMBER: case RSLC_OP_SWIZZLE: case RSLC_OP_CONVERT:
      case RSLC_OP_EXPR: case RSLC_OP_RETURN: case RSLC_OP_CASE:
         rslc_rm_walk(r, n->a, apply);
         return;
      case RSLC_OP_BUILTIN:
         cnt = n->b ? rslc_list_len(c, n->b) : 0;
         if (cnt && rslc_rm_is_frame(r, rslc_list_item(c, n->b, 0)))
         {
            const struct rslc_type *st   = rslc_node_at(c,
                  rslc_list_item(c, n->b, 0))->type;
            if (!rslc_rm_supported(r, n, cnt, st))
            {
               r->fail = true;
               return;
            }
            if (r->rm->colour && (n->a == RSLC_BFN_TEXTURESIZE
                     || n->a == RSLC_BFN_TEXTUREQUERYLOD
                     || n->a == RSLC_BFN_TEXTUREQUERYLEVELS))
               return;
            if (r->rm->colour && !apply
                  && (n->a == RSLC_BFN_TEXTUREGATHER
                     || n->a == RSLC_BFN_TEXTUREGATHEROFFSET))
            {
               unsigned at, k;
               struct rslc_cval offset;
               memset(&offset, 0, sizeof(offset));
               if (n->a == RSLC_BFN_TEXTUREGATHEROFFSET
                     && !rslc_const_eval(c, rslc_list_item(c, n->b, 2), &offset))
               { r->fail = true; return; }
               for (at = 0; at < r->ncolours; at++)
               {
                  struct rslc_rm_colour_call *call = &r->colours[at];
                  if (call->bfn != n->a || call->nargs != cnt
                        || call->offset[0] != (int32_t)offset.v[0]
                        || call->offset[1] != (int32_t)offset.v[1]) continue;
                  for (k = 0; k < cnt; k++)
                     if (call->args[k] != rslc_node_at(c,
                              rslc_list_item(c, n->b, k))->type) break;
                  if (k == cnt) break;
               }
               if (at == r->ncolours)
               {
                  struct rslc_rm_colour_call *call;
                  if (at == 64) { r->fail = true; return; }
                  call = &r->colours[r->ncolours++];
                  call->bfn = n->a;
                  call->nargs = cnt;
                  call->offset[0] = (int32_t)offset.v[0];
                  call->offset[1] = (int32_t)offset.v[1];
                  for (k = 0; k < cnt; k++)
                     call->args[k] = rslc_node_at(c,
                           rslc_list_item(c, n->b, k))->type;
               }
            }
            r->touched = true;
            for (i = 1; i < cnt; i++)
               rslc_rm_walk(r, rslc_list_item(c, n->b, i), apply);
            if (apply)
            {
               uint32_t f;
               if (r->rm->colour && n->a != RSLC_BFN_TEXTUREGATHER
                     && n->a != RSLC_BFN_TEXTUREGATHEROFFSET)
               {
                  struct rslc_node original = *n;
                  uint32_t arg, args;
                  for (f = 1; f < c->prog.nfuncs; f++)
                     if (!strcmp(c->prog.funcs[f]->name->str,
                              "rarch_sample_colour")) break;
                  if (f == c->prog.nfuncs) { r->fail = true; return; }
                  arg = rslc_node_new(c, RSLC_OP_BUILTIN, original.type,
                        original.a, original.b, original.c, original.aux,
                        original.line, RSLC_PREC_NONE);
                  args = rslc_list_new(c, &arg, 1);
                  n = rslc_node_at(c, node);
                  n->op = RSLC_OP_CALL;
                  n->a = f;
                  n->b = args;
                  return;
               }
               f = rslc_rm_helper(r, n->a, cnt, st, n);
               if (!f)
               {
                  r->fail = true;
                  return;
               }
               n->op = RSLC_OP_CALL;
               n->a  = f;
            }
            return;
         }
         for (i = 0; i < cnt; i++)
            rslc_rm_walk(r, rslc_list_item(c, n->b, i), apply);
         return;
      case RSLC_OP_CALL:
      {
         uint32_t             mask = rslc_rm_mask(r, n);
         uint32_t             nspecs = r->nspecs;
         struct rslc_rm_spec *s    = rslc_rm_spec(r, n->a, mask);
         if (!s)
            return;
         /* rewriting finds every spec the scan did */
         if (apply && r->nspecs != nspecs)
         {
            r->fail = true;
            return;
         }
         cnt = n->b ? rslc_list_len(c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            if (!(mask & (1u << i)))
               rslc_rm_walk(r, rslc_list_item(c, n->b, i), apply);
         if (apply)
            n->a = s->clone;
         return;
      }
      case RSLC_OP_CONSTRUCT: case RSLC_OP_BLOCK: case RSLC_OP_FOR:
      case RSLC_OP_SWITCH:
         if (n->op == RSLC_OP_SWITCH)
            rslc_rm_walk(r, n->a, apply);
         cnt = n->b ? rslc_list_len(c, n->b) : 0;
         for (i = 0; i < cnt; i++)
            rslc_rm_walk(r, rslc_list_item(c, n->b, i), apply);
         return;
      default:
         rslc_rm_walk(r, n->a, apply);
         rslc_rm_walk(r, n->b, apply);
         rslc_rm_walk(r, n->c, apply);
         return;
   }
}

/* Every function main reaches, each way the frame is passed to it. */
static void rslc_rm_scan(struct rslc_rm *r, bool apply)
{
   struct rslc_ctx  *c  = r->c;
   struct rslc_prog *pr = &c->prog;
   uint32_t          i, k;
   if (!rslc_rm_spec(r, pr->main_fn->id, 0))
      return;
   for (k = 0; k < r->nspecs && !r->fail; k++)
   {
      const struct rslc_func *f = pr->funcs[r->specs[k].clone];
      uint32_t mask = r->specs[k].mask;
      for (i = 0; i < f->nparams && i < 32; i++)
         if (mask & (1u << i))
            r->frame[f->params[i]->id] = 1;
      rslc_rm_walk(r, f->body, apply);
      for (i = 0; i < f->nparams && i < 32; i++)
         if (mask & (1u << i))
            r->frame[f->params[i]->id] = 0;
   }
   for (i = 1; i < pr->nvars && !r->fail; i++)
      if (pr->vars[i]->global && pr->vars[i]->init)
         rslc_rm_walk(r, pr->vars[i]->init, apply);
}

/* ---- cloning ---- */

static struct rslc_var *rslc_rm_var_copy(struct rslc_rm *r, const struct rslc_var *src)
{
   struct rslc_var *v = rslc_front_var_copy(r->c, src);
   if (v && src->id < r->nvars0)
      r->vmap[src->id] = v->id;
   return v;
}

static uint32_t rslc_rm_copy(struct rslc_rm *r, uint32_t node);

static uint32_t rslc_rm_copy_list(struct rslc_rm *r, uint32_t list)
{
   struct rslc_ctx *c = r->c;
   uint32_t         cnt, i, *items, out;
   struct rslc_mark mark;
   if (!list)
      return 0;
   cnt = rslc_list_len(c, list);
   rslc_scratch_mark(c, &mark);
   if (!(items = (uint32_t*)rslc_scratch_alloc(c, (cnt ? cnt : 1) * sizeof(*items))))
      return 0;
   for (i = 0; i < cnt; i++)
   {
      uint32_t it = rslc_list_item(c, list, i);
      items[i]    = it ? rslc_rm_copy(r, it) : 0;
      if (it && !items[i])
         return 0;
   }
   out = rslc_list_new(c, items, cnt);
   rslc_scratch_release(c, &mark);
   return out;
}

/* A copy of the tree at @node with the clone's own variables. */
static uint32_t rslc_rm_copy(struct rslc_rm *r, uint32_t node)
{
   struct rslc_ctx        *c = r->c;
   const struct rslc_node *n;
   struct rslc_node        t;
   if (!node || r->fail)
      return 0;
   n = rslc_node_at(c, node);
   t = *n;
   switch (n->op)
   {
      case RSLC_OP_CONST: case RSLC_OP_BREAK: case RSLC_OP_CONTINUE:
      case RSLC_OP_DISCARD:
         break;
      case RSLC_OP_VAR:
         if (n->a < r->nvars0 && r->vmap[n->a])
            t.a = r->vmap[n->a];
         break;
      case RSLC_OP_DECL:
      {
         struct rslc_var *v = rslc_rm_var_copy(r, c->prog.vars[n->a]);
         if (!v)
            return 0;
         if (v->init && !(v->init = rslc_rm_copy(r, v->init)))
            return 0;
         t.a = v->id;
         break;
      }
      case RSLC_OP_MEMBER:
         t.a = rslc_rm_copy(r, n->a);
         break;
      case RSLC_OP_CALL: case RSLC_OP_BUILTIN:
         t.b = rslc_rm_copy_list(r, n->b);
         break;
      case RSLC_OP_CONSTRUCT: case RSLC_OP_BLOCK: case RSLC_OP_FOR:
         t.b = rslc_rm_copy_list(r, n->b);
         break;
      case RSLC_OP_SWITCH:
         t.a = rslc_rm_copy(r, n->a);
         t.b = rslc_rm_copy_list(r, n->b);
         break;
      default:
         t.a = n->a ? rslc_rm_copy(r, n->a) : 0;
         t.b = n->b ? rslc_rm_copy(r, n->b) : 0;
         t.c = n->c ? rslc_rm_copy(r, n->c) : 0;
         break;
   }
   if (c->failed)
      return 0;
   return rslc_node_new(c, (enum rslc_op)t.op, t.type, t.a, t.b, t.c, t.aux, t.line, t.prec);
}

/* Function @s->fid written again for spec @s, named apart. */
static bool rslc_rm_clone(struct rslc_rm *r, struct rslc_rm_spec *s)
{
   struct rslc_ctx        *c  = r->c;
   struct rslc_prog       *pr = &c->prog;
   const struct rslc_func *src = pr->funcs[s->fid];
   struct rslc_func       *f;
   char                    name[96];
   size_t                  len;
   uint32_t                i;

   if (!(f = (struct rslc_func*)rslc_arena_zalloc(c, sizeof(*f))))
      return false;
   memset(r->vmap, 0, r->nvars0 * sizeof(*r->vmap));
   len = src->name->len < 64 ? src->name->len : 64;
   memcpy(name, src->name->str, len);
   memcpy(name + len, "_rarch_rect", 11);
   len += 11;
   {
      unsigned v = (unsigned)(s - r->specs), d = 100;
      for (; d; d /= 10)
         name[len++] = (char)('0' + (v / d) % 10);
   }
   if (!(f->name = rslc_sym(c, name, len)))
      return false;
   f->ret     = src->ret;
   f->line    = src->line;
   f->nparams = src->nparams;
   if (src->nparams)
   {
      if (!(f->params = (struct rslc_var**)rslc_arena_alloc(c,
                  src->nparams * sizeof(*f->params))))
         return false;
      for (i = 0; i < src->nparams; i++)
         if (!(f->params[i] = rslc_rm_var_copy(r, src->params[i])))
            return false;
   }
   if (!(f->body = rslc_rm_copy(r, src->body)))
      return false;
   if (pr->nfuncs == pr->funcs_cap)
   {
      uint32_t           ncap = pr->funcs_cap * 2;
      struct rslc_func **nv   = (struct rslc_func**)rslc_arena_alloc(c, ncap * sizeof(*nv));
      if (!nv)
         return false;
      memcpy(nv, pr->funcs, pr->nfuncs * sizeof(*nv));
      pr->funcs     = nv;
      pr->funcs_cap = ncap;
   }
   f->id                   = pr->nfuncs;
   pr->funcs[pr->nfuncs++] = f;
   s->clone                = f->id;
   return true;
}

/* ---- the helpers ---- */

/* The helper parsed for builtin @bfn with @nargs arguments, the first
 * a @sampler. */
static uint32_t rslc_rm_helper(struct rslc_rm *r, unsigned bfn, unsigned nargs,
      const struct rslc_type *sampler, const struct rslc_node *node)
{
   struct rslc_ctx  *c = r->c;
   const char       *bn = rslc_bfn_name(bfn);
   char              name[48];
   size_t            len;
   struct rslc_sym  *s;
   uint32_t          i;
   if (r->rm->colour)
   {
      struct rslc_cval offset;
      unsigned at, k;
      memset(&offset, 0, sizeof(offset));
      if (bfn == RSLC_BFN_TEXTUREGATHEROFFSET
            && !rslc_const_eval(c, rslc_list_item(c, node->b, 2), &offset)) return 0;
      for (at = 0; at < r->ncolours; at++)
      {
         const struct rslc_rm_colour_call *call = &r->colours[at];
         if (call->bfn != bfn || call->nargs != nargs
               || call->offset[0] != (int32_t)offset.v[0]
               || call->offset[1] != (int32_t)offset.v[1]) continue;
         for (k = 0; k < nargs; k++)
            if (call->args[k] != rslc_node_at(c,
                     rslc_list_item(c, node->b, k))->type) break;
         if (k == nargs) break;
      }
      if (at == r->ncolours) return 0;
      /* C89 has no snprintf: 20 characters and ten digits fit */
      sprintf(name, "rarch_colour_gather_%u", at);
      len = strlen(name);
   }
   else
   {
      if (!bn) return 0;
      len = strlen(bn);
      if (len > sizeof(name) - 12) return 0;
      memcpy(name, "rarch_rect_", 11);
      memcpy(name + 11, bn, len);
      len += 11;
   }
   if (!(s = rslc_sym(c, name, len)))
      return 0;
   for (i = 1; i < c->prog.nfuncs; i++)
   {
      const struct rslc_func *f = c->prog.funcs[i];
      if (     f->name == s && f->nparams == nargs && f->body
            && f->params[0]->type == sampler)
      {
         unsigned k;
         if (!r->rm->colour) return f->id;
         for (k = 1; k < nargs; k++)
            if (f->params[k]->type != rslc_node_at(c,
                     rslc_list_item(c, node->b, k))->type) break;
         if (k == nargs) return f->id;
      }
   }
   return 0;
}

/* @s into @b, "$R", "$C" and "$T" spelled as the rect, clamp and
 * texels members are named. */
static bool rslc_rm_text(struct rslc_rm *r, struct rslc_pbuf *b, const char *s)
{
   struct rslc_ctx *c = r->c;
   for (; *s; s++)
   {
      if (*s == '$' && (s[1] == 'R' || s[1] == 'C' || s[1] == 'T'))
      {
         const char *nm = s[1] == 'R' ? r->rm->rect_name
            : s[1] == 'C' ? r->rm->clamp_name : r->rm->texels_name;
         if (!rslc_pbuf_puts(c, b, nm))
            return false;
         s++;
         continue;
      }
      if (!rslc_pbuf_putc(c, b, *s))
         return false;
   }
   return true;
}

/* The nearest texel's helper: with an offset (@off) and for a gather
 * (@gather), unwrapped. */
static bool rslc_rm_text_near(struct rslc_rm *r, struct rslc_pbuf *b,
      bool off, bool gather)
{
   enum rslc_remap_wrap w = r->rm->wrap;
   bool wraps = w == RSLC_REMAP_WRAP_REPEAT || w == RSLC_REMAP_WRAP_MIRROR;
   bool ok    = rslc_rm_text(r, b, "ivec2 rarch_rect_near")
      && rslc_rm_text(r, b, off ? "_o" : "")
      && rslc_rm_text(r, b, gather ? "_g" : "")
      && rslc_rm_text(r, b, "(vec2 rarch_rect_c, vec2 rarch_rect_z")
      && rslc_rm_text(r, b, off ? ", ivec2 rarch_rect_o)\n{\n" : ")\n{\n");
   if (ok && wraps && off)
      ok = rslc_rm_text(r, b, "rarch_rect_c = rarch_rect_c + vec2(rarch_rect_o) / rarch_rect_z;\n");
   if (ok && w == RSLC_REMAP_WRAP_REPEAT)
      ok = rslc_rm_text(r, b, "rarch_rect_c = rarch_rect_c - floor(rarch_rect_c);\n");
   else if (ok && wraps)
   {
      ok = rslc_rm_text(r, b,
            "vec2 rarch_rect_h = rarch_rect_c * 0.5;\n"
            "vec2 rarch_rect_f = rarch_rect_h - floor(rarch_rect_h);\n");
      if (ok && gather)
         ok = rslc_rm_text(r, b, "rarch_rect_c = rarch_rect_f + rarch_rect_f;\n");
      else if (ok)
         ok = rslc_rm_text(r, b,
               "vec2 rarch_rect_g = 1.0 - rarch_rect_f;\n"
               "rarch_rect_c = vec2("
               "rarch_rect_f.x < 0.5 ? rarch_rect_f.x + rarch_rect_f.x : rarch_rect_g.x + rarch_rect_g.x, "
               "rarch_rect_f.y < 0.5 ? rarch_rect_f.y + rarch_rect_f.y : rarch_rect_g.y + rarch_rect_g.y);\n");
   }
   if (ok)
      ok = rslc_rm_text(r, b, "vec2 rarch_rect_uv = rarch_rect_c * rarch_rect_z;\n");
   if (ok && gather)
      ok = rslc_rm_text(r, b, "rarch_rect_uv = rarch_rect_uv - 0.5;\n");
   if (ok)
      ok = rslc_rm_text(r, b, "ivec2 rarch_rect_i = ivec2(floor(rarch_rect_uv));\n");
   if (ok && off && !wraps)
      ok = rslc_rm_text(r, b, "rarch_rect_i = rarch_rect_i + rarch_rect_o;\n");
   return ok && rslc_rm_text(r, b, "return rarch_rect_i;\n}\n");
}

/* Builtin @bn's helper for linear filtering: its parameters after
 * the coordinate are @params, with an offset (@off) folded into the
 * coordinate, and the sample is @call at the moved coordinate.  Edge
 * and border wrap only: linear filtering mixes across the rectangle's
 * edge with repeat and mirror, which the clamp cannot keep. */
static bool rslc_rm_text_linear(struct rslc_rm *r, struct rslc_pbuf *b,
      const char *bn, const char *params, bool off, const char *call)
{
   bool border = r->rm->wrap == RSLC_REMAP_WRAP_BORDER;
   bool ok = rslc_rm_text(r, b, "vec4 rarch_rect_")
      && rslc_rm_text(r, b, bn)
      && rslc_rm_text(r, b, "(sampler2D rarch_rect_s, vec2 rarch_rect_c")
      && rslc_rm_text(r, b, params)
      && rslc_rm_text(r, b, ")\n{\nvec4 rarch_rect_r = $R;\nvec4 rarch_rect_l = $C;\n");
   if (ok && off)
      ok = rslc_rm_text(r, b, "rarch_rect_c = rarch_rect_c + vec2(rarch_rect_o) / $T.xy;\n");
   if (ok && border)
      ok = rslc_rm_text(r, b,
            "vec2 rarch_rect_t = rarch_rect_c * $T.xy - 0.5;\n"
            "vec2 rarch_rect_lo = clamp(rarch_rect_t + 1.0, 0.0, 1.0);\n"
            "vec2 rarch_rect_hi = clamp($T.xy - rarch_rect_t, 0.0, 1.0);\n"
            "vec2 rarch_rect_in = rarch_rect_lo * rarch_rect_hi;\n"
            "float rarch_rect_inner = rarch_rect_in.x * rarch_rect_in.y;\n");
   if (ok)
      ok = rslc_rm_text(r, b,
            "rarch_rect_c = clamp(rarch_rect_c * rarch_rect_r.xy + rarch_rect_r.zw, "
            "rarch_rect_l.xy, rarch_rect_l.zw);\nreturn ")
         && rslc_rm_text(r, b, call)
         && rslc_rm_text(r, b, border ? " * rarch_rect_inner;\n}\n" : ";\n}\n");
   return ok;
}

/* Builtin @bn's helper for nearest filtering: the texel the sampler
 * picks, fetched; the frame has one level, so a bias, a level or
 * gradients choose nothing. */
static bool rslc_rm_text_nearest(struct rslc_rm *r, struct rslc_pbuf *b,
      const char *bn, const char *params, bool off)
{
   return rslc_rm_text(r, b, "vec4 rarch_rect_")
      && rslc_rm_text(r, b, bn)
      && rslc_rm_text(r, b, "(sampler2D rarch_rect_s, vec2 rarch_rect_c")
      && rslc_rm_text(r, b, params)
      && rslc_rm_text(r, b, ")\n{\nreturn rarch_rect_fetch(rarch_rect_s, rarch_rect_near")
      && rslc_rm_text(r, b, off ? "_o(rarch_rect_c, $T.xy, rarch_rect_o)"
            : "(rarch_rect_c, $T.xy)")
      && rslc_rm_text(r, b, ", ivec2($T.xy), ivec2($T.zw));\n}\n");
}

static bool rslc_rm_text_gather(struct rslc_rm *r, struct rslc_pbuf *b,
      bool off, bool comp)
{
   static const char *const ends[4] = {
      "ivec2(rarch_rect_i0.x, rarch_rect_i1.y)", "rarch_rect_i1",
      "ivec2(rarch_rect_i1.x, rarch_rect_i0.y)", "rarch_rect_i0" };
   unsigned k;
   bool ok = rslc_rm_text(r, b, off ? "vec4 rarch_rect_textureGatherOffset"
            : "vec4 rarch_rect_textureGather")
      && rslc_rm_text(r, b, "(sampler2D rarch_rect_s, vec2 rarch_rect_c")
      && rslc_rm_text(r, b, off ? ", ivec2 rarch_rect_o" : "")
      && rslc_rm_text(r, b, comp ? ", int rarch_rect_k" : "")
      && rslc_rm_text(r, b, ")\n{\n"
            "ivec2 rarch_rect_n = ivec2($T.xy);\n"
            "ivec2 rarch_rect_org = ivec2($T.zw);\n"
            "ivec2 rarch_rect_i0 = rarch_rect_near")
      && rslc_rm_text(r, b, off ? "_o_g(rarch_rect_c, $T.xy, rarch_rect_o);\n"
            : "_g(rarch_rect_c, $T.xy);\n")
      && rslc_rm_text(r, b, "ivec2 rarch_rect_i1 = rarch_rect_i0 + ivec2(1);\n");
   for (k = 0; ok && k < 4; k++)
      ok = rslc_rm_text(r, b, "vec4 rarch_rect_v")
         && rslc_pbuf_putu(r->c, b, k)
         && rslc_rm_text(r, b, " = rarch_rect_fetch(rarch_rect_s, ")
         && rslc_rm_text(r, b, ends[k])
         && rslc_rm_text(r, b, ", rarch_rect_n, rarch_rect_org);\n");
   return ok && rslc_rm_text(r, b, comp
         ? "return vec4(rarch_rect_v0[rarch_rect_k], rarch_rect_v1[rarch_rect_k], "
           "rarch_rect_v2[rarch_rect_k], rarch_rect_v3[rarch_rect_k]);\n}\n"
         : "return vec4(rarch_rect_v0[0], rarch_rect_v1[0], "
           "rarch_rect_v2[0], rarch_rect_v3[0]);\n}\n");
}

/* Typed wrappers preserve the sampling operation itself. The IR walk
 * only redirects the selected samplers, including function arguments. */
static bool rslc_rm_colour_type(struct rslc_rm *r, struct rslc_pbuf *b,
      const struct rslc_type *type)
{
   const char *base = type->base == RSLC_BASE_FLOAT ? "float"
      : type->base == RSLC_BASE_INT ? "int" : "uint";
   if (type->kind == RSLC_TY_SAMPLER2D)
      return rslc_rm_text(r, b, "sampler2D");
   if (type->kind == RSLC_TY_SCALAR) return rslc_rm_text(r, b, base);
   if (type->kind != RSLC_TY_VEC) return false;
   return rslc_rm_text(r, b, type->base == RSLC_BASE_FLOAT ? "vec"
         : type->base == RSLC_BASE_INT ? "ivec" : "uvec")
      && rslc_pbuf_putu(r->c, b, type->rows);
}

static bool rslc_rm_colour_args(struct rslc_rm *r, struct rslc_pbuf *b,
      unsigned count)
{
   unsigned k;
   for (k = 0; k < count; k++)
      if (!(rslc_rm_text(r, b, k ? ", a" : "a")
               && rslc_pbuf_putu(r->c, b, k))) return false;
   return true;
}

static bool rslc_rm_colour_snippet(struct rslc_rm *r, struct rslc_pbuf *b)
{
   unsigned i, k;
   bool ok = rslc_rm_text(r, b,
         "#version 450\n"
         "vec4 rarch_sample_colour(vec4 v) {\n"
         "if ($R.w == 0.0) return v;\n"
         "vec3 x = vec3(dot($R.xyz, v.rgb), dot($C.xyz, v.rgb), dot($T.xyz, v.rgb));\n"
         "return vec4(sign(x) * pow(abs(x), vec3($C.w)), v.a);\n}\n");
   for (i = 0; ok && i < r->ncolours; i++)
   {
      const struct rslc_rm_colour_call *call = &r->colours[i];
      const char *bn = rslc_bfn_name(call->bfn);
      unsigned gather_args = call->bfn == RSLC_BFN_TEXTUREGATHEROFFSET ? 3 : 2;
      char offset[64];
      /* C89 has no snprintf: two longs and the text fit in 64 */
      sprintf(offset, ", ivec2(%ld, %ld)",
            (long)call->offset[0], (long)call->offset[1]);
      ok = rslc_rm_text(r, b, "vec4 ")
         && rslc_rm_text(r, b, "rarch_colour_gather_") && rslc_pbuf_putu(r->c, b, i)
         && rslc_rm_text(r, b, "(");
      for (k = 0; ok && k < call->nargs; k++)
         ok = rslc_rm_text(r, b, k ? ", " : "")
            && rslc_rm_colour_type(r, b, call->args[k])
            && rslc_rm_text(r, b, " a") && rslc_pbuf_putu(r->c, b, k);
      ok = ok && rslc_rm_text(r, b, ") {\n");
      ok = ok && rslc_rm_text(r, b, "if ($R.w == 0.0) {\n");
      for (k = 0; ok && k < (call->nargs > gather_args ? 4u : 1u); k++)
      {
         if (call->nargs > gather_args)
            ok = rslc_rm_text(r, b, "if (a")
               && rslc_pbuf_putu(r->c, b, gather_args)
               && rslc_rm_text(r, b, " == ") && rslc_pbuf_putu(r->c, b, k)
               && rslc_rm_text(r, b, ") ");
         ok = ok && rslc_rm_text(r, b, "return ") && rslc_rm_text(r, b, bn)
            && rslc_rm_text(r, b, "(") && rslc_rm_colour_args(r, b, 2)
            && (gather_args == 2 || rslc_rm_text(r, b, offset))
            && rslc_rm_text(r, b, ", ") && rslc_pbuf_putu(r->c, b, k)
            && rslc_rm_text(r, b, ");\n");
      }
      ok = ok && rslc_rm_text(r, b, "}\n");
      for (k = 0; ok && k < 4; k++)
         ok = rslc_rm_text(r, b, "vec4 c") && rslc_pbuf_putu(r->c, b, k)
            && rslc_rm_text(r, b, " = ") && rslc_rm_text(r, b, bn)
            && rslc_rm_text(r, b, "(") && rslc_rm_colour_args(r, b, 2)
            && (gather_args == 2 || rslc_rm_text(r, b, offset))
            && rslc_rm_text(r, b, ", ") && rslc_pbuf_putu(r->c, b, k)
            && rslc_rm_text(r, b, ");\n");
      ok = ok && rslc_rm_text(r, b, "vec4 result;\n");
      for (k = 0; ok && k < 4; k++)
         ok = rslc_rm_text(r, b, "result[") && rslc_pbuf_putu(r->c, b, k)
            && rslc_rm_text(r, b, "] = rarch_sample_colour(vec4(c0[")
            && rslc_pbuf_putu(r->c, b, k) && rslc_rm_text(r, b, "], c1[")
            && rslc_pbuf_putu(r->c, b, k) && rslc_rm_text(r, b, "], c2[")
            && rslc_pbuf_putu(r->c, b, k) && rslc_rm_text(r, b, "], c3[")
            && rslc_pbuf_putu(r->c, b, k) && rslc_rm_text(r, b, "]))[")
            && (call->nargs > gather_args
               ? rslc_rm_text(r, b, "a") && rslc_pbuf_putu(r->c, b, gather_args)
               : rslc_rm_text(r, b, "0")) && rslc_rm_text(r, b, "];\n");
      ok = ok && rslc_rm_text(r, b, "return result;\n}\n");

   }
   return ok;
}

/* The helpers for the pass's sampling, as GLSL. */
static bool rslc_rm_planar_snippet(struct rslc_rm *r, struct rslc_pbuf *b)
{
   return rslc_rm_colour_snippet(r, b) && rslc_rm_text(r, b,
         "ivec2 rarch_planar_size(sampler2D s) {\n"
         "ivec2 n=textureSize(s,0);int h=(n.y-1)/2;\n"
         "if((n.y&3)==0)h=n.y/2-1;return ivec2(n.x,h); }\n"
         "vec4 rarch_planar_pixel(sampler2D s,ivec2 p) {\n"
         "ivec2 n=rarch_planar_size(s);p=clamp(p,ivec2(0),n-1);\n"
         "int ch=(n.y+1)/2;int tag=int(floor(texelFetch(s,ivec2(0,n.y+2*ch),0).r*255.0+.5));\n"
         "bool full=(tag&1)!=0;bool hd=(tag&2)!=0;\n")
      && rslc_rm_text(r, b,
         "float y=texelFetch(s,p,0).r;\n"
         "float u=texelFetch(s,ivec2(p.x/2,n.y+p.y/2),0).r-128.0/255.0;\n"
         "float v=texelFetch(s,ivec2(p.x/2,n.y+ch+p.y/2),0).r-128.0/255.0;\n"
         "float yy=full?y:(19077.0/16384.0)*y+(-305232.0/16384.0)/255.0;\n")
      && rslc_rm_text(r, b,
         "vec4 k=hd?(full?vec4(25802,-3069,-7670,30402):vec4(29372,-3494,-8731,34610))\n"
         ":(full?vec4(22970,-5638,-11700,29032):vec4(26149,-6419,-13320,33050));\n"
         "k=k/16384.0;vec3 rgb=vec3(yy)+vec3(k.x*v,k.y*u+k.z*v,k.w*u);\n"
         "return vec4(floor(clamp(rgb,0.0,1.0)*255.0+.5)/255.0,1.0); }\n")
      && rslc_rm_text(r, b,
         "vec4 rarch_rect_texelFetch(sampler2D s,ivec2 p,int lod) {return rarch_sample_colour(rarch_planar_pixel(s,p));}\n"
         "ivec2 rarch_rect_textureSize(sampler2D s,int lod) {return rarch_planar_size(s);}\n"
         "vec4 rarch_rect_texture(sampler2D s,vec2 uv) {\n"
         "vec2 q=uv*vec2(rarch_planar_size(s));\n")
      && rslc_rm_text(r, b, r->rm->linear
         ? "ivec2 p=ivec2(floor(q-.5));vec2 f=fract(q-.5);\n"
           "vec4 a=mix(rarch_planar_pixel(s,p),rarch_planar_pixel(s,p+ivec2(1,0)),f.x);\n"
           "vec4 z=mix(rarch_planar_pixel(s,p+ivec2(0,1)),rarch_planar_pixel(s,p+ivec2(1,1)),f.x);\n"
           "return rarch_sample_colour(mix(a,z,f.y));}\n"
         : "return rarch_sample_colour(rarch_planar_pixel(s,ivec2(floor(q))));}\n");
}

static bool rslc_rm_snippet(struct rslc_rm *r, struct rslc_pbuf *b)
{
   enum rslc_remap_wrap w = r->rm->wrap;
   unsigned i;
   bool ok = rslc_rm_text(r, b, "#version 450\n");

   /* the texel wrapped into the rectangle: the remainder the float
    * quotient gives, made exact by two corrections */
   if (ok && (w == RSLC_REMAP_WRAP_REPEAT || w == RSLC_REMAP_WRAP_MIRROR))
      ok = rslc_rm_text(r, b,
            "ivec2 rarch_rect_mod(ivec2 rarch_rect_i, ivec2 rarch_rect_n)\n{\n"
            "ivec2 rarch_rect_q = ivec2(floor(vec2(rarch_rect_i) / vec2(rarch_rect_n)));\n"
            "ivec2 rarch_rect_m = rarch_rect_i - rarch_rect_q * rarch_rect_n;\n"
            "rarch_rect_m = ivec2("
            "rarch_rect_m.x < 0 ? rarch_rect_m.x + rarch_rect_n.x : rarch_rect_m.x, "
            "rarch_rect_m.y < 0 ? rarch_rect_m.y + rarch_rect_n.y : rarch_rect_m.y);\n") && rslc_rm_text(r, b,
            "return ivec2("
            "rarch_rect_m.x >= rarch_rect_n.x ? rarch_rect_m.x - rarch_rect_n.x : rarch_rect_m.x, "
            "rarch_rect_m.y >= rarch_rect_n.y ? rarch_rect_m.y - rarch_rect_n.y : rarch_rect_m.y);\n}\n");
   if (ok)
      ok = rslc_rm_text(r, b, "ivec2 rarch_rect_wrap(ivec2 rarch_rect_i, ivec2 rarch_rect_n)\n{\n");
   if (ok && w == RSLC_REMAP_WRAP_REPEAT)
      ok = rslc_rm_text(r, b, "return rarch_rect_mod(rarch_rect_i, rarch_rect_n);\n}\n");
   else if (ok && w == RSLC_REMAP_WRAP_MIRROR)
      ok = rslc_rm_text(r, b,
            "ivec2 rarch_rect_n2 = rarch_rect_n + rarch_rect_n;\n"
            "ivec2 rarch_rect_m = rarch_rect_mod(rarch_rect_i, rarch_rect_n2);\n"
            "ivec2 rarch_rect_a = rarch_rect_n2 - ivec2(1) - rarch_rect_m;\n"
            "return ivec2("
            "rarch_rect_m.x < rarch_rect_n.x ? rarch_rect_m.x : rarch_rect_a.x, "
            "rarch_rect_m.y < rarch_rect_n.y ? rarch_rect_m.y : rarch_rect_a.y);\n}\n");
   else if (ok)
      ok = rslc_rm_text(r, b,
            "return clamp(rarch_rect_i, ivec2(0), rarch_rect_n - ivec2(1));\n}\n");

   /* a texel of the rectangle, wrapped; border wrap's transparent black
    * outside it */
   if (ok)
      ok = rslc_rm_text(r, b,
            "vec4 rarch_rect_fetch(sampler2D rarch_rect_s, ivec2 rarch_rect_i, "
            "ivec2 rarch_rect_n, ivec2 rarch_rect_org)\n{\n");
   if (ok && w == RSLC_REMAP_WRAP_BORDER)
      ok = rslc_rm_text(r, b,
            "bool rarch_rect_in = all(greaterThanEqual(rarch_rect_i, ivec2(0))) "
            "&& all(lessThan(rarch_rect_i, rarch_rect_n));\n");
   if (ok)
      ok = rslc_rm_text(r, b,
            "vec4 rarch_rect_v = texelFetch(rarch_rect_s, "
            "rarch_rect_wrap(rarch_rect_i, rarch_rect_n) + rarch_rect_org, 0);\n");
   if (ok)
      ok = rslc_rm_text(r, b, w == RSLC_REMAP_WRAP_BORDER
            ? "return rarch_rect_in ? rarch_rect_v : vec4(0.0);\n}\n"
            : "return rarch_rect_v;\n}\n");

   ok = ok && rslc_rm_text_near(r, b, false, false)
      && rslc_rm_text_near(r, b, true, false)
      && rslc_rm_text_near(r, b, false, true)
      && rslc_rm_text_near(r, b, true, true);

   /* the samples: linear filtering with repeat or mirror was refused */
   if (ok && r->rm->linear)
      ok = rslc_rm_text_linear(r, b, "texture", "", false,
               "texture(rarch_rect_s, rarch_rect_c)")
         && rslc_rm_text_linear(r, b, "texture", ", float rarch_rect_b", false,
               "texture(rarch_rect_s, rarch_rect_c, rarch_rect_b)")
         && rslc_rm_text_linear(r, b, "textureLod", ", float rarch_rect_b", false,
               "textureLod(rarch_rect_s, rarch_rect_c, rarch_rect_b)")
         && rslc_rm_text_linear(r, b, "textureOffset", ", ivec2 rarch_rect_o", true,
               "texture(rarch_rect_s, rarch_rect_c)")
         && rslc_rm_text_linear(r, b, "textureOffset",
               ", ivec2 rarch_rect_o, float rarch_rect_b", true,
               "texture(rarch_rect_s, rarch_rect_c, rarch_rect_b)")
         && rslc_rm_text_linear(r, b, "textureLodOffset",
               ", float rarch_rect_b, ivec2 rarch_rect_o", true,
               "textureLod(rarch_rect_s, rarch_rect_c, rarch_rect_b)")
         && rslc_rm_text_linear(r, b, "textureGrad",
               ", vec2 rarch_rect_dx, vec2 rarch_rect_dy", false,
               "textureGrad(rarch_rect_s, rarch_rect_c, "
               "rarch_rect_dx * rarch_rect_r.xy, rarch_rect_dy * rarch_rect_r.xy)")
         && rslc_rm_text_linear(r, b, "textureGradOffset",
               ", vec2 rarch_rect_dx, vec2 rarch_rect_dy, ivec2 rarch_rect_o", true,
               "textureGrad(rarch_rect_s, rarch_rect_c, "
               "rarch_rect_dx * rarch_rect_r.xy, rarch_rect_dy * rarch_rect_r.xy)");
   else if (ok)
      ok = rslc_rm_text_nearest(r, b, "texture", "", false)
         && rslc_rm_text_nearest(r, b, "texture", ", float rarch_rect_b", false)
         && rslc_rm_text_nearest(r, b, "textureLod", ", float rarch_rect_b", false)
         && rslc_rm_text_nearest(r, b, "textureOffset", ", ivec2 rarch_rect_o", true)
         && rslc_rm_text_nearest(r, b, "textureOffset",
               ", ivec2 rarch_rect_o, float rarch_rect_b", true)
         && rslc_rm_text_nearest(r, b, "textureLodOffset",
               ", float rarch_rect_b, ivec2 rarch_rect_o", true)
         && rslc_rm_text_nearest(r, b, "textureGrad",
               ", vec2 rarch_rect_dx, vec2 rarch_rect_dy", false)
         && rslc_rm_text_nearest(r, b, "textureGradOffset",
               ", vec2 rarch_rect_dx, vec2 rarch_rect_dy, ivec2 rarch_rect_o", true);

   /* gathers, fetches and the size, whatever the filtering; fetches
    * and the size of an integer frame too */
   ok = ok
      && rslc_rm_text_gather(r, b, false, false)
      && rslc_rm_text_gather(r, b, false, true)
      && rslc_rm_text_gather(r, b, true, false)
      && rslc_rm_text_gather(r, b, true, true);
   for (i = 0; ok && i < 3; i++)
   {
      static const char *const pfx[3] = { "", "i", "u" };
      ok = rslc_rm_text(r, b, pfx[i])
         && rslc_rm_text(r, b, "vec4 rarch_rect_texelFetch(")
         && rslc_rm_text(r, b, pfx[i])
         && rslc_rm_text(r, b, "sampler2D rarch_rect_s, ivec2 rarch_rect_p, int rarch_rect_b)\n{\n"
               "return texelFetch(rarch_rect_s, rarch_rect_p + ivec2($T.zw), rarch_rect_b);\n}\n")
         && rslc_rm_text(r, b, pfx[i])
         && rslc_rm_text(r, b, "vec4 rarch_rect_texelFetchOffset(")
         && rslc_rm_text(r, b, pfx[i])
         && rslc_rm_text(r, b, "sampler2D rarch_rect_s, ivec2 rarch_rect_p, "
               "int rarch_rect_b, ivec2 rarch_rect_o)\n{\n"
               "return texelFetch(rarch_rect_s, rarch_rect_p + ivec2($T.zw) + rarch_rect_o, rarch_rect_b);\n}\n"
               "ivec2 rarch_rect_textureSize(")
         && rslc_rm_text(r, b, pfx[i])
         && rslc_rm_text(r, b, "sampler2D rarch_rect_s, int rarch_rect_b)\n{\n"
               "return ivec2($T.xy);\n}\n");
   }
   return ok;
}

/* ---- the block ---- */

/* Where the block the remap names ends; false for one holding what the
 * SPIR-V rewrite cannot measure (a struct member) or a uniform block at
 * another set and binding. */
static bool rslc_rm_block_end(struct rslc_rm *r, unsigned idx, uint32_t *end)
{
   const struct rslc_prog      *pr = &r->c->prog;
   const struct rslc_blockdecl *b  = &pr->blocks[idx];
   uint32_t i;
   *end = 0;
   if (!pr->has_block[idx])
      return true;
   if (     idx == 0
         && (   (b->set == RSLC_UNSET ? 0 : b->set) != r->rm->set
             || b->binding != r->rm->binding))
      return false;
   for (i = 0; i < b->type->nfields; i++)
   {
      const struct rslc_type *t = b->type->fields[i].type;
      uint32_t a, s, st, off;
      if (t->kind == RSLC_TY_STRUCT)
         return false;
      rslc_layout_of_type(t, b->std140, &a, &s, &st);
      (void)a;
      (void)st;
      off = rslc_layout_field_offset(b->type, i, b->std140);
      if (off + s > *end)
         *end = off + s;
   }
   return true;
}

/* The three members, after the block's own at @base, or in a block of
 * their own; bound by name for the helpers. */
static bool rslc_rm_block_add(struct rslc_rm *r, unsigned idx, uint32_t end,
      uint32_t base)
{
   struct rslc_ctx       *c   = r->c;
   struct rslc_prog      *pr  = &c->prog;
   struct rslc_blockdecl *b   = &pr->blocks[idx];
   const struct rslc_type *v4 = rslc_type_basic(c, RSLC_TY_VEC, RSLC_BASE_FLOAT, 4, 1);
   const char *names[3];
   uint32_t old = pr->has_block[idx] ? b->type->nfields : 0;
   uint32_t at  = (end + 15) & ~15u;   /* where a vec4 would go */
   uint32_t pad = (base - at) / 16;
   uint32_t n   = old + (pad ? 1 : 0) + 3;
   struct rslc_field *f;
   struct rslc_type  *st;
   uint32_t i;

   names[0] = r->rm->rect_name;
   names[1] = r->rm->clamp_name;
   names[2] = r->rm->texels_name;
   if (!v4 || !(f = (struct rslc_field*)rslc_arena_zalloc(c, n * sizeof(*f))))
      return false;
   if (old)
      memcpy(f, b->type->fields, old * sizeof(*f));
   i = old;
   if (pad)
   {
      f[i].type = pad == 1 ? v4 : rslc_type_array(c, v4, pad);
      f[i].name = rslc_sym(c, "rarch_rect_pad", 14);
      if (!f[i].type || !f[i].name)
         return false;
      i++;
   }
   for (; i < n; i++)
   {
      const char *nm = names[i - (n - 3)];
      f[i].type      = v4;
      f[i].precision = RSLC_PREC_HIGH;
      if (!(f[i].name = rslc_sym(c, nm, strlen(nm))))
         return false;
   }
   if (!pr->has_block[idx])
   {
      b->instance = rslc_sym(c, "rarch_rect", 10);
      b->binding  = idx == 0 ? r->rm->binding : RSLC_UNSET;
      b->set      = idx == 0 ? r->rm->set : RSLC_UNSET;
      b->line     = 0;
      b->push     = idx == 1;
      b->std140   = idx == 0;
      if (!b->instance)
         return false;
   }
   if (!(st = rslc_type_struct(c, pr->has_block[idx] ? b->type->name
               : rslc_sym(c, "RARCH_Rect", 10), f, n)))
      return false;
   b->type              = st;
   pr->has_block[idx]   = true;
   for (i = n - 3; i < n; i++)
   {
      struct rslc_var *v = rslc_front_global(c, f[i].name, v4);
      if (!v)
         return false;
      v->storage   = RSLC_ST_MEMBER;
      v->block     = idx;
      v->member    = i;
      v->precision = RSLC_PREC_HIGH;
   }
   return true;
}

bool rslc_remap_run(struct rslc_ctx *c)
{
   struct rslc_prog        *pr = &c->prog;
   const struct rslc_remap *rm = c->opts->remap;
   struct rslc_rm           r;
   struct rslc_pbuf         text;
   unsigned                 idx = rm->where == RSLC_REMAP_UBO ? 0 : 1;
   uint32_t                 i, k, end, base;
   uint32_t                 original_vars = pr->nvars;
   uint8_t                 *frame;
   bool                     any = false, ok;

   c->remap = RSLC_REMAP_UNSUPPORTED;
   if (rm->planar && rm->colour) return true;
   memset(&r, 0, sizeof(r));
   r.c  = c;
   r.rm = rm;
   if (!(r.frame = (uint8_t*)rslc_arena_zalloc(c, pr->nvars + 1)))
      return false;
   for (i = 1; i < pr->nvars; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (v->storage != RSLC_ST_SAMPLER || !v->name)
         continue;
      for (k = 0; k < rm->sampler_count; k++)
         if (     strlen(rm->samplers[k]) == v->name->len
               && !memcmp(rm->samplers[k], v->name->str, v->name->len))
         {
            r.frame[i] = 1;
            any        = true;
            break;
         }
   }
   if (!any)
   {
      c->remap = RSLC_REMAP_UNCHANGED;
      return true;
   }
   if (!rslc_rm_block_end(&r, idx, &end))
      return true;
   base = end > rm->offset ? end : rm->offset;
   base = (base + 15) & ~15u;
   if (idx == 1 && base + 48 > RSLC_REMAP_PUSH_LIMIT)
      return true;

   if (rm->colour && !(r.colours = (struct rslc_rm_colour_call*)rslc_arena_zalloc(c,
               64 * sizeof(*r.colours)))) return false;
   if (!(r.specs = (struct rslc_rm_spec*)rslc_arena_alloc(c,
               RSLC_RM_MAX_SPECS * sizeof(*r.specs))))
      return false;
   rslc_rm_scan(&r, false);
   if (c->failed)
      return false;
   if (r.fail)
      return true;
   if (!r.touched)
   {
      c->remap = RSLC_REMAP_UNCHANGED;
      return true;
   }

   /* the members, then the helpers parsed after the stage */
   if (!rslc_rm_block_add(&r, idx, end, base))
      return false;
   if (!rslc_pbuf_init(c, &text, 0, 6144))
      return false;
   ok = (rm->planar ? rslc_rm_planar_snippet(&r, &text)
         : rm->colour ? rslc_rm_colour_snippet(&r, &text) : rslc_rm_snippet(&r, &text))
      && rslc_front_parse(c, (const char*)text.data, text.len);
   rslc_pbuf_free(c, &text);
   if (!ok)
      return false;

   /* the functions the frame is passed to, written again, then every
    * read rewritten */
   r.nvars0 = pr->nvars;
   if (!(r.vmap = (uint32_t*)rslc_arena_alloc(c, (pr->nvars + 1) * sizeof(*r.vmap))))
      return false;
   for (k = 0; k < r.nspecs; k++)
      if (r.specs[k].mask && !rslc_rm_clone(&r, &r.specs[k]))
         return false;
   /* The scan clears temporary parameter flags. Keep the sampler
    * matches and clear only the new helper and clone variables. */
   if (!(frame = (uint8_t*)rslc_arena_alloc(c, pr->nvars + 1)))
      return false;
   memcpy(frame, r.frame, original_vars);
   memset(frame + original_vars, 0, pr->nvars + 1 - original_vars);
   r.frame = frame;
   rslc_rm_scan(&r, true);
   if (!c->failed && r.fail)
      rslc_err(c, "remap: a read the scan took would not rewrite", NULL, 0);
   if (c->failed || r.fail)
      return false;
   c->remap = RSLC_REMAP_REWRITTEN;
   return true;
}
