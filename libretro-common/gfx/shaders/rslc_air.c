/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rslc_air.c).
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
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* rslc: Metal's binary shader format, AIR (RSLC_AIR).
 *
 * The parsed stage goes straight to the .metallib Metal loads: one
 * function, main0, in AIR, the Apple Intermediate Representation - LLVM
 * bitcode that calls functions of Apple's and says in metadata what its
 * parameters are.  Apple's compiler of Metal source is not needed then.
 *
 * It is a backend of its own beside the SPIR-V one, and walks the same
 * program.  The interface is the one the MSL printer (rslc_emit.c) gives
 * the same stage: the uniform block is buffer 0 and the push block buffer
 * 1, a sampler's texture and sampler are at its binding, an attribute is
 * at its location, a varying is user(locn<location>), an output is
 * color(<location>).  A caller that takes one can take the other, and
 * falls back to the source where this refuses a stage: what it has no
 * form of is an error, never something near it.
 *
 * Apple does not document AIR.  This is that of Metal 2.0 (macOS 10.13,
 * iOS 11), after what Apple's own compiler wrote of RetroArch's shaders.
 * Records are in the form LLVM has read since 3.7, with no abbreviation.
 *
 * RSLC_EXTENDED adds what an emulator's stages take, in the MSL's
 * interface again: a block or buffer at the index its binding says, an
 * array of samplers as one texture and sampler for each at bindings one
 * after another, a storage image at its texture index, an input attachment
 * as what the colour attachment has.  What such a stage reads that Metal
 * 2.0 has no function for is in the AIR of Metal 2.3 (RSLC_AIR_MACOS_11,
 * RSLC_AIR_IOS_14).
 *
 * Every variable has a place on the stack, which LLVM takes away again;
 * one for the stage, as GLSL has no recursion.  A call is expanded where
 * it is made: the printer has Metal inline every function as well. */

#include <string.h>

#include "rslc_share.h"

#ifdef RSLC_AIR

#include <lrc_hash.h>

#define AIR_DATALAYOUT \
   "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64" \
   "-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64" \
   "-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256" \
   "-v512:512:512-v1024:1024:1024-n8:16:32"

/* What one stage may come to once its calls are expanded: more is left to
 * Metal's own compiler. */
#define AIR_MAX_INSTS 262144u
#define AIR_MAX_DEPTH 64
#define AIR_MAX_CTL   64
#define AIR_MAX_ARGS  80
#define AIR_MAX_ATTRS 16

/* ------------------------------------------------------------------ */
/* The module                                                          */
/* ------------------------------------------------------------------ */

enum air_tkind
{
   AIR_T_VOID = 0, AIR_T_FLOAT, AIR_T_HALF, AIR_T_INT, AIR_T_PTR, AIR_T_ARRAY, AIR_T_VEC,
   AIR_T_STRUCT, AIR_T_OPAQUE, AIR_T_FUNC, AIR_T_META
};

struct air_ty
{
   const char *name;    /* a struct's, or NULL */
   uint32_t    a;       /* a width, a count, a pointer's address space */
   uint32_t    b;       /* the element, what is pointed to, a result; a struct: packed */
   uint32_t    ops;     /* members or parameters: where in type_ops */
   uint32_t    kind;
};

/* A value: what it is, and its place among its kind plus one.  0 is none. */
#define AIR_R_INST   0x00000000u
#define AIR_R_CONST  0x20000000u
#define AIR_R_FN     0x40000000u
#define AIR_R_ARG    0x60000000u
#define AIR_R_GLOBAL 0x80000000u
#define AIR_R_SLOT   0xA0000000u
#define AIR_R_KIND   0xE0000000u
#define AIR_R_INDEX  0x1FFFFFFFu

enum air_ckind { AIR_C_NULL = 0, AIR_C_UNDEF, AIR_C_INT, AIR_C_FLOAT, AIR_C_AGG };

struct air_const
{
   uint32_t type;
   uint32_t kind;
   uint32_t v;       /* bits; an aggregate: where in const_ops */
   uint32_t n;       /* an aggregate's count */
   uint32_t next;    /* in its hash bucket, plus one */
   uint32_t hash;
};

struct air_fn
{
   const char *name;
   uint32_t    type;
   uint32_t    ret;
   uint32_t    attr;
};

struct air_global
{
   uint32_t type;    /* what it holds */
   uint32_t init;    /* workgroup memory: undefined, and it is written */
   uint32_t space;   /* 2 a constant, 3 workgroup memory */
};

/* An instruction: its operation and operand count, a detail, its result's
 * type, its operands */
enum air_iop
{
   AIR_I_BIN = 0, AIR_I_CAST, AIR_I_CMP, AIR_I_SELECT, AIR_I_CALL, AIR_I_LOAD, AIR_I_STORE,
   AIR_I_GEP, AIR_I_EXV, AIR_I_INV, AIR_I_EXE, AIR_I_INE, AIR_I_SHUF, AIR_I_PHI, AIR_I_BR,
   AIR_I_CONDBR, AIR_I_SWITCH, AIR_I_RET, AIR_I_LABEL
};
#define AIR_I_HDR 3u   /* words before the operands */

/* LLVM's numbers */
#define AIR_ADD  0
#define AIR_SUB  1
#define AIR_MUL  2
#define AIR_UDIV 3
#define AIR_SDIV 4
#define AIR_UREM 5
#define AIR_SREM 6
#define AIR_SHL  7
#define AIR_LSHR 8
#define AIR_ASHR 9
#define AIR_AND  10
#define AIR_OR   11
#define AIR_XOR  12

#define AIR_TRUNC   0
#define AIR_ZEXT    1
#define AIR_BITCAST 11

#define AIR_OEQ 1
#define AIR_OGT 2
#define AIR_OGE 3
#define AIR_OLT 4
#define AIR_OLE 5
#define AIR_UNO 8
#define AIR_UNE 14
#define AIR_IEQ 32
#define AIR_INE 33
#define AIR_UGT 34
#define AIR_UGE 35
#define AIR_ULT 36
#define AIR_ULE 37
#define AIR_SGT 38
#define AIR_SGE 39
#define AIR_SLT 40
#define AIR_SLE 41

/* Attribute lists, by number; the entry point's own is the first */
#define AIR_A_MAIN   1
#define AIR_A_PURE   2   /* nounwind readnone */
#define AIR_A_SAMPLE 3   /* argmemonly convergent nounwind readonly, a texture, a sampler */
#define AIR_A_QUAD   4   /* convergent nounwind */
#define AIR_A_TEX    5   /* argmemonly nounwind readonly, a texture */
#ifdef RSLC_EXTENDED
#define AIR_A_WRITE  6   /* nounwind */
#define AIR_A_OWN    6u
#else
#define AIR_A_OWN    5u
#endif

struct air_arg
{
   uint32_t type;
   uint32_t ptr;     /* a buffer, texture or sampler: 2 where it is written */
};

struct air_label
{
   uint32_t at;      /* its number among the blocks plus one */
   uint32_t refs;    /* branches to it so far */
};

/* What a variable is while the stage is written */
enum air_vkind { AIR_V_NONE = 0, AIR_V_SLOT, AIR_V_VALUE, AIR_V_CONST, AIR_V_SAMPLER };

struct air_var
{
   uint32_t kind;
   uint32_t ref;     /* the place, the value, the constant; a sampler: its texture's argument */
   uint32_t global;  /* a constant that is indexed: where it lies */
   uint32_t sel;     /* a sampler that is one of an array, chosen by this: */
   uint32_t count;   /* one of so many, @ref the first's */
};

struct air_ctl
{
   uint32_t brk;
   uint32_t cont;
};

/* A place that is read and written */
struct air_lv
{
   const struct rslc_type *t;    /* of what lies there, before sw */
   uint32_t ptr;                 /* a pointer to it; a block: its first byte */
   uint32_t off;                 /* a block: the byte offset */
   uint32_t dyn;                 /* and what is added to it, or 0 */
   uint32_t comp;                /* one component of the vector, chosen by this */
   uint8_t  sw[4];               /* components of the vector, n of them */
   uint8_t  n;
   uint8_t  space;               /* a block: 1 a buffer's, 2 a constant's */
   bool     block;
   bool     std140;
   bool     readonly;
};

/* A vertex attribute, for the container */
struct air_attr
{
   const char *name;
   uint32_t    loc;
   uint32_t    kind;
};

struct air_emit
{
   struct rslc_ctx *c;
   bool             ok;

   struct rslc_pbuf types;       /* struct air_ty */
   struct rslc_pbuf type_ops;    /* uint32_t */
   struct rslc_pbuf consts;      /* struct air_const */
   struct rslc_pbuf const_ops;   /* uint32_t */
   struct rslc_pbuf fns;         /* struct air_fn */
   struct rslc_pbuf globals;     /* struct air_global */
   struct rslc_pbuf slots;       /* uint32_t: the type each holds */
   struct rslc_pbuf vtypes;      /* uint32_t: each result's type */
   struct rslc_pbuf code;        /* uint32_t: the instructions */
   struct rslc_pbuf labels;      /* struct air_label */
   struct rslc_pbuf md;          /* uint32_t: the metadata's records: code, count, operands */
   struct rslc_pbuf out;         /* the bitstream */

   uint32_t        *chash;       /* constants by their hash, plus one */
   uint32_t         nchash;      /* a power of two */
   struct air_arg   args[AIR_MAX_ARGS];
   struct air_attr  attrs[AIR_MAX_ATTRS];
   uint32_t         nargs;
   uint32_t         nattrs;
   uint32_t         nmd;
   uint32_t         ninsts;
   uint32_t         nblocks;
   uint32_t         cur;         /* the label of the block being written; 0 when nothing
                                  * reaches what would come */

   /* types everything uses */
   uint32_t t_void, t_float, t_half, t_i1, t_i8, t_i32, t_meta, t_bytes;

   struct air_var  *vars;
   uint8_t         *used;
   uint8_t         *active[RSLC_MAX_BLOCKS];
   uint32_t         block_ptr[RSLC_MAX_BLOCKS];
   uint8_t          block_used[RSLC_MAX_BLOCKS];
   bool             later;       /* Metal 2.3's */
   bool             fetches;     /* reads what a colour attachment has */
   struct air_ctl   ctl[AIR_MAX_CTL];
   uint32_t         nctl;
   uint32_t         ret_slot;
   uint32_t         ret_label;
   uint32_t         depth;

   /* the bitstream */
   uint32_t         word;
   uint32_t         word_bits;
   uint32_t         width;
};

#define AIR_COUNT(pb, T) ((uint32_t)((pb).len / sizeof(T)))
#define AIR_AT(pb, T, i) (((T*)(void*)(pb).data) + (i))

static uint32_t air_fail(struct air_emit *e, const char *why, const char *what, uint32_t line)
{
   if (e->ok && !e->c->failed)
      rslc_err(e->c, why, what, line);
   e->ok = false;
   return 0;
}

static void air_put(struct air_emit *e, struct rslc_pbuf *pb, const void *src, size_t len)
{
   if (e->ok && len && !rslc_pbuf_put(e->c, pb, src, len))
      e->ok = false;
}

/* A string kept for the compile, the same address for the same one */
static const char *air_str(struct air_emit *e, const char *s, size_t len)
{
   const char *r = rslc_intern(e->c, s, len);
   if (!r)
      e->ok = false;
   return r ? r : "";
}

static const char *air_strz(struct air_emit *e, const char *s)
{
   return air_str(e, s, strlen(s));
}

/* --- types --- */

static uint32_t air_type(struct air_emit *e, unsigned kind, uint32_t a, uint32_t b,
      const uint32_t *ops, const char *name)
{
   struct air_ty t;
   uint32_t i, n = AIR_COUNT(e->types, struct air_ty);
   uint32_t nops = (kind == AIR_T_STRUCT || kind == AIR_T_FUNC) ? a : 0;

   for (i = 0; i < n; i++)
   {
      const struct air_ty *o = AIR_AT(e->types, struct air_ty, i);
      if (o->kind != kind || o->a != a || o->b != b || o->name != name)
         continue;
      if (nops && memcmp(AIR_AT(e->type_ops, uint32_t, o->ops), ops, nops * sizeof(uint32_t)))
         continue;
      return i;
   }
   t.kind = kind;
   t.a    = a;
   t.b    = b;
   t.name = name;
   t.ops  = AIR_COUNT(e->type_ops, uint32_t);
   air_put(e, &e->type_ops, ops, nops * sizeof(uint32_t));
   air_put(e, &e->types, &t, sizeof(t));
   return e->ok ? n : 0;
}

static uint32_t air_ptr(struct air_emit *e, uint32_t to, uint32_t space)
{
   return air_type(e, AIR_T_PTR, space, to, NULL, NULL);
}

static uint32_t air_vec(struct air_emit *e, uint32_t elem, uint32_t n)
{
   return n > 1 ? air_type(e, AIR_T_VEC, n, elem, NULL, NULL) : elem;
}

static const struct air_ty *air_ty(struct air_emit *e, uint32_t t)
{
   return AIR_AT(e->types, struct air_ty, t);
}

/* How many components, 1 for a scalar */
static uint32_t air_width(struct air_emit *e, uint32_t t)
{
   return air_ty(e, t)->kind == AIR_T_VEC ? air_ty(e, t)->a : 1;
}

/* A vector's component type, a scalar's own */
static uint32_t air_scalar(struct air_emit *e, uint32_t t)
{
   return air_ty(e, t)->kind == AIR_T_VEC ? air_ty(e, t)->b : t;
}

static uint32_t air_base(struct air_emit *e, enum rslc_base base)
{
   switch (base)
   {
      case RSLC_BASE_FLOAT: return e->t_float;
      case RSLC_BASE_INT:
      case RSLC_BASE_UINT:  return e->t_i32;
      case RSLC_BASE_BOOL:  return e->t_i1;
      default:              break;
   }
   return air_fail(e, "air: no form of this type", NULL, 0);
}

/* The type of a value of @t; in memory, and within an array or a struct, a
 * bool is a byte. */
static uint32_t air_rtype(struct air_emit *e, const struct rslc_type *t, bool mem)
{
   uint32_t ops[64];
   uint32_t i;
   switch (t->kind)
   {
      case RSLC_TY_VOID:
         return e->t_void;
      case RSLC_TY_SCALAR:
      case RSLC_TY_VEC:
         return air_vec(e, mem && t->base == RSLC_BASE_BOOL ? e->t_i8
               : air_base(e, (enum rslc_base)t->base), t->rows);
      case RSLC_TY_MAT:
         return air_type(e, AIR_T_ARRAY, t->cols,
               air_vec(e, air_base(e, (enum rslc_base)t->base), t->rows), NULL, NULL);
      case RSLC_TY_ARRAY:
         return air_type(e, AIR_T_ARRAY, t->array_len, air_rtype(e, t->elem, true), NULL, NULL);
      case RSLC_TY_STRUCT:
         if (t->nfields > 64)
            break;
         for (i = 0; i < t->nfields; i++)
            ops[i] = air_rtype(e, t->fields[i].type, true);
         return air_type(e, AIR_T_STRUCT, t->nfields, 0, ops, NULL);
      default:
         break;
   }
   return air_fail(e, "air: no form of this type", NULL, 0);
}

static bool air_flat(const struct rslc_type *t)
{
   return t->kind == RSLC_TY_SCALAR || t->kind == RSLC_TY_VEC;
}

static bool air_membool(const struct rslc_type *t)
{
   return air_flat(t) && t->base == RSLC_BASE_BOOL;
}

/* What an address of one is a multiple of, wherever it lies */
static uint32_t air_alignof(const struct rslc_type *t)
{
   return air_flat(t) && t->base != RSLC_BASE_BOOL ? 4 : 1;
}

/* The parts of a matrix, an array or a struct */
static uint32_t air_parts(const struct rslc_type *t)
{
   return t->kind == RSLC_TY_MAT ? t->cols : t->kind == RSLC_TY_ARRAY ? t->array_len
      : t->kind == RSLC_TY_STRUCT ? t->nfields : 0;
}

static const struct rslc_type *air_part(struct air_emit *e, const struct rslc_type *t, uint32_t i)
{
   const struct rslc_type *r;
   if (t->kind == RSLC_TY_ARRAY)
      return t->elem;
   if (t->kind == RSLC_TY_STRUCT)
      return t->fields[i].type;
   r = rslc_type_basic(e->c, t->kind == RSLC_TY_MAT ? RSLC_TY_VEC : RSLC_TY_SCALAR,
         (enum rslc_base)t->base, t->kind == RSLC_TY_MAT ? t->rows : 1, 1);
   if (!r)
   {
      e->ok = false;
      return t;
   }
   return r;
}

/* --- constants --- */

static uint32_t air_const(struct air_emit *e, uint32_t type, unsigned kind, uint32_t v,
      const uint32_t *ops, uint32_t n)
{
   struct air_const k;
   uint32_t i, h = type * 31u + kind, at;
   if (kind == AIR_C_AGG)
      for (i = 0; i < n; i++)
         h = (h ^ ops[i]) * 16777619u;
   else
      h = (h ^ v) * 16777619u;
   h ^= h >> 15;
   at = AIR_COUNT(e->consts, struct air_const);
   if (at >= e->nchash)
   {
      uint32_t  nh = e->nchash ? e->nchash * 2 : 256;
      uint32_t *ch = (uint32_t*)rslc_arena_zalloc(e->c, nh * sizeof(*ch));
      if (!ch)
      {
         e->ok = false;
         return 0;
      }
      for (i = 0; i < at; i++)
      {
         struct air_const *o = AIR_AT(e->consts, struct air_const, i);
         o->next = ch[o->hash & (nh - 1)];
         ch[o->hash & (nh - 1)] = i + 1;
      }
      e->chash  = ch;
      e->nchash = nh;
   }
   k.hash = h;
   h     &= e->nchash - 1;
   for (at = e->chash[h]; at && e->ok; )
   {
      const struct air_const *o = AIR_AT(e->consts, struct air_const, at - 1);
      if (o->hash == k.hash && o->type == type && o->kind == kind && o->n == n && (kind == AIR_C_AGG
               ? !memcmp(AIR_AT(e->const_ops, uint32_t, o->v), ops, n * sizeof(uint32_t))
               : o->v == v))
         return at | AIR_R_CONST;
      at = o->next;
   }
   k.type = type;
   k.kind = kind;
   k.v    = v;
   k.n    = n;
   k.next = e->chash[h];
   if (kind == AIR_C_AGG)
   {
      k.v = AIR_COUNT(e->const_ops, uint32_t);
      air_put(e, &e->const_ops, ops, n * sizeof(uint32_t));
   }
   air_put(e, &e->consts, &k, sizeof(k));
   if (!e->ok)
      return 0;
   e->chash[h] = AIR_COUNT(e->consts, struct air_const);
   return e->chash[h] | AIR_R_CONST;
}

static uint32_t air_ci(struct air_emit *e, uint32_t v)
{
   return air_const(e, e->t_i32, AIR_C_INT, v, NULL, 0);
}

static uint32_t air_cb(struct air_emit *e, bool v)
{
   return air_const(e, e->t_i1, AIR_C_INT, v, NULL, 0);
}

static uint32_t air_cf(struct air_emit *e, float f)
{
   uint32_t v;
   memcpy(&v, &f, sizeof(v));
   return air_const(e, e->t_float, AIR_C_FLOAT, v, NULL, 0);
}

static uint32_t air_null(struct air_emit *e, uint32_t type)
{
   return air_const(e, type, AIR_C_NULL, 0, NULL, 0);
}

static uint32_t air_undef(struct air_emit *e, uint32_t type)
{
   return air_const(e, type, AIR_C_UNDEF, 0, NULL, 0);
}

/* A vector, an array or a struct of constants */
static uint32_t air_cagg(struct air_emit *e, uint32_t type, const uint32_t *refs, uint32_t n)
{
   return air_const(e, type, AIR_C_AGG, 0, refs, n);
}

/* A constant in every component of @type */
static uint32_t air_csplat(struct air_emit *e, uint32_t k, uint32_t type)
{
   uint32_t refs[4];
   uint32_t i, n = air_width(e, type);
   if (n == 1 || n > 4)
      return k;
   for (i = 0; i < n; i++)
      refs[i] = k;
   return air_cagg(e, type, refs, n);
}

/* --- functions and values --- */

static uint32_t air_fn(struct air_emit *e, const char *name, uint32_t type, uint32_t ret,
      uint32_t attr)
{
   struct air_fn f;
   uint32_t i, n = AIR_COUNT(e->fns, struct air_fn);
   for (i = 0; i < n; i++)
      if (AIR_AT(e->fns, struct air_fn, i)->name == name)
         return (i + 1) | AIR_R_FN;
   f.name = name;
   f.type = type;
   f.ret  = ret;
   f.attr = attr;
   air_put(e, &e->fns, &f, sizeof(f));
   return e->ok ? (n + 1) | AIR_R_FN : 0;
}

static uint32_t air_tyof(struct air_emit *e, uint32_t ref)
{
   uint32_t i = (ref & AIR_R_INDEX) - 1;
   if (!ref || !e->ok)
      return e->t_i32;
   switch (ref & AIR_R_KIND)
   {
      case AIR_R_INST:   return *AIR_AT(e->vtypes, uint32_t, i);
      case AIR_R_CONST:  return AIR_AT(e->consts, struct air_const, i)->type;
      case AIR_R_ARG:    return e->args[i].type;
      case AIR_R_SLOT:   return air_ptr(e, *AIR_AT(e->slots, uint32_t, i), 0);
      case AIR_R_GLOBAL:
      {
         const struct air_global *g = AIR_AT(e->globals, struct air_global, i);
         return air_ptr(e, g->type, g->space);
      }
      default:           break;
   }
   return e->t_i32;
}

/* @type: the result's, or t_void when it has none */
static uint32_t air_inst(struct air_emit *e, unsigned op, uint32_t sub, uint32_t type,
      const uint32_t *ops, uint32_t n)
{
   uint32_t h[AIR_I_HDR];
   if (!e->ok || !e->cur)
      return 0;
   if (++e->ninsts > AIR_MAX_INSTS)
      return air_fail(e, "air: a stage this long is left to Metal's compiler", NULL, 0);
   h[0] = op | (n << 8);
   h[1] = sub;
   h[2] = type;
   air_put(e, &e->code, h, sizeof(h));
   air_put(e, &e->code, ops, n * sizeof(uint32_t));
   if (type == e->t_void || !e->ok)
      return 0;
   air_put(e, &e->vtypes, &type, sizeof(type));
   return e->ok ? AIR_COUNT(e->vtypes, uint32_t) | AIR_R_INST : 0;
}

/* A place on the stack */
static uint32_t air_slot(struct air_emit *e, uint32_t type)
{
   air_put(e, &e->slots, &type, sizeof(type));
   return e->ok ? AIR_COUNT(e->slots, uint32_t) | AIR_R_SLOT : 0;
}

static uint32_t air_bin(struct air_emit *e, unsigned op, uint32_t a, uint32_t b)
{
   uint32_t o[2];
   o[0] = a;
   o[1] = b;
   return air_inst(e, AIR_I_BIN, op, air_tyof(e, a), o, 2);
}

static uint32_t air_cast(struct air_emit *e, unsigned op, uint32_t v, uint32_t to)
{
   return air_inst(e, AIR_I_CAST, op, to, &v, 1);
}

static uint32_t air_cmp(struct air_emit *e, unsigned pred, uint32_t a, uint32_t b)
{
   uint32_t o[2];
   o[0] = a;
   o[1] = b;
   return air_inst(e, AIR_I_CMP, pred, air_vec(e, e->t_i1, air_width(e, air_tyof(e, a))), o, 2);
}

static uint32_t air_select(struct air_emit *e, uint32_t cond, uint32_t a, uint32_t b)
{
   uint32_t o[3];
   o[0] = a;
   o[1] = b;
   o[2] = cond;
   return air_inst(e, AIR_I_SELECT, 0, air_tyof(e, a), o, 3);
}

/* What lies there; @align a power of two */
static uint32_t air_load(struct air_emit *e, uint32_t ptr, uint32_t align)
{
   uint32_t t = air_tyof(e, ptr);
   if (!e->ok)
      return 0;
   return air_inst(e, AIR_I_LOAD, align, air_ty(e, t)->b, &ptr, 1);
}

static void air_store(struct air_emit *e, uint32_t ptr, uint32_t v, uint32_t align)
{
   uint32_t o[2];
   o[0] = ptr;
   o[1] = v;
   if (!v && e->cur)
      air_fail(e, "air: internal: nothing to store", NULL, 0);
   air_inst(e, AIR_I_STORE, align, e->t_void, o, 2);
}

/* A value as it lies in memory, and back */
static uint32_t air_to_mem(struct air_emit *e, const struct rslc_type *t, uint32_t v)
{
   return air_membool(t) ? air_cast(e, AIR_ZEXT, v, air_rtype(e, t, true)) : v;
}

static uint32_t air_from_mem(struct air_emit *e, const struct rslc_type *t, uint32_t v)
{
   return air_membool(t) ? air_cast(e, AIR_TRUNC, v, air_rtype(e, t, false)) : v;
}

static uint32_t air_elem(struct air_emit *e, uint32_t v, uint32_t i)
{
   uint32_t o[2];
   uint32_t t = air_tyof(e, v);
   if (air_width(e, t) == 1)
      return v;
   o[0] = v;
   o[1] = i;
   return air_inst(e, AIR_I_EXE, 0, air_ty(e, t)->b, o, 2);
}

static uint32_t air_elemi(struct air_emit *e, uint32_t v, uint32_t i)
{
   return air_elem(e, v, air_ci(e, i));
}

static uint32_t air_insert(struct air_emit *e, uint32_t v, uint32_t s, uint32_t i)
{
   uint32_t o[3];
   o[0] = v;
   o[1] = s;
   o[2] = i;
   return air_inst(e, AIR_I_INE, 0, air_tyof(e, v), o, 3);
}

/* Components of @v by number, as a vector of @n */
static uint32_t air_shuffle(struct air_emit *e, uint32_t v, const uint8_t *sw, uint32_t n)
{
   uint32_t o[3], k[4];
   uint32_t i, t = air_tyof(e, v);
   if (n == 1)
      return air_elemi(e, v, sw[0]);
   for (i = 0; i < n; i++)
      k[i] = air_ci(e, sw[i]);
   o[0] = v;
   o[1] = air_undef(e, t);
   o[2] = air_cagg(e, air_vec(e, e->t_i32, n), k, n);
   if (!e->ok)
      return 0;
   return air_inst(e, AIR_I_SHUF, 0, air_vec(e, air_scalar(e, t), n), o, 3);
}

static uint32_t air_splat(struct air_emit *e, uint32_t s, uint32_t n)
{
   static const uint8_t zero[4] = { 0, 0, 0, 0 };
   uint32_t t = air_tyof(e, s);
   if (n < 2 || air_width(e, t) > 1)
      return s;
   t = air_vec(e, t, n);
   if ((s & AIR_R_KIND) == AIR_R_CONST)
      return air_csplat(e, s, t);
   return air_shuffle(e, air_insert(e, air_undef(e, t), s, air_ci(e, 0)), zero, n);
}

/* A vector of @n scalars */
static uint32_t air_build(struct air_emit *e, const uint32_t *s, uint32_t n)
{
   uint32_t i, r, t;
   if (n == 1)
      return s[0];
   t = air_vec(e, air_tyof(e, s[0]), n);
   for (i = 0; i < n && (s[i] & AIR_R_KIND) == AIR_R_CONST; i++) { }
   if (i == n)
      return air_cagg(e, t, s, n);
   r = air_undef(e, t);
   for (i = 0; i < n; i++)
      r = air_insert(e, r, s[i], air_ci(e, i));
   return r;
}

/* A part of a matrix, an array or a struct, and that part put in it */
static uint32_t air_get(struct air_emit *e, const struct rslc_type *t, uint32_t v, uint32_t i)
{
   const struct rslc_type *pt = air_part(e, t, i);
   uint32_t o[2];
   o[0] = v;
   o[1] = i;
   return air_from_mem(e, pt, air_inst(e, AIR_I_EXV, 0, air_rtype(e, pt, true), o, 2));
}

static uint32_t air_set(struct air_emit *e, const struct rslc_type *t, uint32_t v, uint32_t i,
      uint32_t x)
{
   uint32_t o[3];
   o[0] = v;
   o[1] = air_to_mem(e, air_part(e, t, i), x);
   o[2] = i;
   return air_inst(e, AIR_I_INV, 0, air_tyof(e, v), o, 3);
}

/* --- blocks --- */

static uint32_t air_label(struct air_emit *e)
{
   struct air_label l;
   l.at   = 0;
   l.refs = 0;
   air_put(e, &e->labels, &l, sizeof(l));
   return e->ok ? AIR_COUNT(e->labels, struct air_label) : 0;
}

static void air_br(struct air_emit *e, uint32_t label)
{
   if (!e->cur || !e->ok)
      return;
   AIR_AT(e->labels, struct air_label, label - 1)->refs++;
   air_inst(e, AIR_I_BR, 0, e->t_void, &label, 1);
   e->cur = 0;
}

static void air_condbr(struct air_emit *e, uint32_t cond, uint32_t yes, uint32_t no)
{
   uint32_t o[3];
   if (!e->cur || !e->ok)
      return;
   AIR_AT(e->labels, struct air_label, yes - 1)->refs++;
   AIR_AT(e->labels, struct air_label, no - 1)->refs++;
   o[0] = yes;
   o[1] = no;
   o[2] = cond;
   air_inst(e, AIR_I_CONDBR, 0, e->t_void, o, 3);
   e->cur = 0;
}

/* The label's code starts here, and what came before falls into it.  Where
 * neither that nor a branch leads to it, nothing is written. */
static void air_place(struct air_emit *e, uint32_t label)
{
   struct air_label *l;
   if (!e->ok)
      return;
   air_br(e, label);
   if (!e->ok)
      return;
   l = AIR_AT(e->labels, struct air_label, label - 1);
   if (!l->refs)
      return;
   l->at  = ++e->nblocks;
   e->cur = label;
}

static uint32_t air_phi2(struct air_emit *e, uint32_t a, uint32_t la, uint32_t b, uint32_t lb)
{
   uint32_t o[4];
   o[0] = a;
   o[1] = la;
   o[2] = b;
   o[3] = lb;
   return air_inst(e, AIR_I_PHI, 0, air_tyof(e, a), o, 4);
}

/* --- Apple's functions --- */

/* @name, @mid and the type's suffix */
static const char *air_name(struct air_emit *e, const char *name, const char *mid, uint32_t t)
{
   char     buf[96];
   uint32_t s = air_scalar(e, t), w = air_width(e, t);
   size_t   n = strlen(name), m = strlen(mid);
   memcpy(buf, name, n);
   memcpy(buf + n, mid, m);
   n       += m;
   buf[n++] = '.';
   if (w > 1)
   {
      buf[n++] = 'v';
      buf[n++] = (char)('0' + w);
   }
   memcpy(buf + n, s == e->t_float ? "f32" : s == e->t_half ? "f16" : "i32", 3);
   return air_str(e, buf, n + 3);
}

static uint32_t air_callfn(struct air_emit *e, const char *name, uint32_t ret,
      const uint32_t *args, uint32_t n, uint32_t attr)
{
   uint32_t o[12], t[12];
   uint32_t i, fnty;
   for (i = 0; i < n; i++)
   {
      o[1 + i] = args[i];
      t[i]     = air_tyof(e, args[i]);
   }
   fnty = air_type(e, AIR_T_FUNC, n, ret, t, NULL);
   if (!e->ok)
      return 0;
   o[0] = air_fn(e, name, fnty, ret, attr);
   return air_inst(e, AIR_I_CALL, attr | (fnty << 8), ret, o, n + 1);
}

/* One that takes and gives the same type: name.v3f32 for a float3 */
static uint32_t air_call(struct air_emit *e, const char *name, uint32_t a, uint32_t b, uint32_t c)
{
   uint32_t o[3];
   uint32_t t = air_tyof(e, a);
   if (!e->ok)
      return 0;
   o[0] = a;
   o[1] = b;
   o[2] = c;
   return air_callfn(e, air_name(e, name, "", t), t, o, c ? 3 : b ? 2 : 1, AIR_A_PURE);
}

/* air.convert.f.v4f32.s.v4i32: the kind and type it becomes, and it was */
static uint32_t air_convert(struct air_emit *e, const char *to, uint32_t tt, const char *from,
      uint32_t v)
{
   uint32_t t = air_tyof(e, v);
   if (!e->ok)
      return 0;
   return air_callfn(e, air_name(e, air_name(e, "air.convert", to, tt), from, t), tt, &v, 1,
         AIR_A_PURE);
}

/* --- metadata: numbered as it comes --- */

static uint32_t air_md(struct air_emit *e, uint32_t code, const uint32_t *ops, uint32_t n)
{
   uint32_t h[2];
   h[0] = code;
   h[1] = n;
   air_put(e, &e->md, h, sizeof(h));
   air_put(e, &e->md, ops, n * sizeof(uint32_t));
   return e->nmd++;
}

static void air_md_chars(struct air_emit *e, uint32_t code, const char *s)
{
   uint32_t h[2];
   h[0] = code;
   h[1] = (uint32_t)strlen(s);
   air_put(e, &e->md, h, sizeof(h));
   while (*s)
   {
      uint32_t ch = (uint8_t)*s++;
      air_put(e, &e->md, &ch, sizeof(ch));
   }
}

static uint32_t air_mds(struct air_emit *e, const char *s)
{
   air_md_chars(e, 1 /* METADATA_STRING */, s);
   return e->nmd++;
}

static uint32_t air_mdv(struct air_emit *e, uint32_t type, uint32_t ref)
{
   uint32_t o[2];
   o[0] = type;
   o[1] = ref;
   return air_md(e, 2 /* METADATA_VALUE */, o, 2);
}

static uint32_t air_mdi(struct air_emit *e, uint32_t v)
{
   return air_mdv(e, e->t_i32, air_ci(e, v));
}

static uint32_t air_mdn(struct air_emit *e, const uint32_t *ids, uint32_t n)
{
   uint32_t i, h[2], id;
   h[0] = 3;   /* METADATA_NODE */
   h[1] = n;
   air_put(e, &e->md, h, sizeof(h));
   for (i = 0; i < n; i++)
   {
      id = ids[i] + 1;
      air_put(e, &e->md, &id, sizeof(id));
   }
   return e->nmd++;
}

/* A node that is built as it goes */
#define AIR_NODE_MAX 24
struct air_node
{
   uint32_t id[AIR_NODE_MAX];
   uint32_t n;
};

static void air_nadd(struct air_emit *e, struct air_node *m, uint32_t id)
{
   if (m->n < AIR_NODE_MAX)
      m->id[m->n++] = id;
   else
      air_fail(e, "air: internal: a long node", NULL, 0);
}

static void air_ns(struct air_emit *e, struct air_node *m, const char *s)
{
   air_nadd(e, m, air_mds(e, s));
}

static void air_ni(struct air_emit *e, struct air_node *m, uint32_t v)
{
   air_nadd(e, m, air_mdi(e, v));
}

static uint32_t air_nend(struct air_emit *e, struct air_node *m)
{
   uint32_t id = air_mdn(e, m->id, m->n);
   m->n = 0;
   return id;
}

/* A named list has no number */
static void air_mdnamed(struct air_emit *e, const char *name, const uint32_t *ids, uint32_t n)
{
   air_md_chars(e, 4 /* METADATA_NAME */, name);
   air_md(e, 10 /* METADATA_NAMED_NODE */, ids, n);
   e->nmd--;
}

/* ------------------------------------------------------------------ */
/* The bitstream                                                       */
/* ------------------------------------------------------------------ */

static void air_bits(struct air_emit *e, uint32_t v, unsigned n)
{
   e->word |= v << e->word_bits;
   if (e->word_bits + n < 32)
   {
      e->word_bits += n;
      return;
   }
   air_put(e, &e->out, &e->word, 4);
   e->word      = e->word_bits ? v >> (32 - e->word_bits) : 0;
   e->word_bits = (e->word_bits + n) & 31;
}

static void air_vbr(struct air_emit *e, uint32_t v, unsigned n)
{
   uint32_t hi = 1u << (n - 1);
   while (v >= hi)
   {
      air_bits(e, (v & (hi - 1)) | hi, n);
      v >>= n - 1;
   }
   air_bits(e, v, n);
}

static void air_align(struct air_emit *e)
{
   if (e->word_bits)
      air_bits(e, 0, 32 - e->word_bits);
}

/* Enters a block; returns where its length goes. */
static uint32_t air_enter(struct air_emit *e, unsigned block, uint32_t *outer)
{
   uint32_t zero = 0, at;
   air_bits(e, 1, e->width);
   air_vbr(e, block, 8);
   air_vbr(e, 4, 4);
   air_align(e);
   at       = AIR_COUNT(e->out, uint32_t);
   air_put(e, &e->out, &zero, 4);
   *outer   = e->width;
   e->width = 4;
   return at;
}

static void air_leave(struct air_emit *e, uint32_t at, uint32_t outer)
{
   air_bits(e, 0, e->width);
   air_align(e);
   if (e->ok)
      *AIR_AT(e->out, uint32_t, at) = AIR_COUNT(e->out, uint32_t) - at - 1;
   e->width = outer;
}

static void air_rec_begin(struct air_emit *e, uint32_t code, uint32_t n)
{
   air_bits(e, 3, e->width);
   air_vbr(e, code, 6);
   air_vbr(e, n, 6);
}

static void air_rec(struct air_emit *e, uint32_t code, const uint32_t *ops, uint32_t n)
{
   uint32_t i;
   air_rec_begin(e, code, n);
   for (i = 0; i < n; i++)
      air_vbr(e, ops[i], 6);
}

static void air_rec_str(struct air_emit *e, uint32_t code, const char *s)
{
   air_rec_begin(e, code, (uint32_t)strlen(s));
   while (*s)
      air_vbr(e, (uint8_t)*s++, 6);
}

/* A value's number: the globals, the functions, the constants, the
 * parameters, the stack, the results */
static uint32_t air_num(struct air_emit *e, uint32_t ref)
{
   uint32_t i = (ref & AIR_R_INDEX) - 1;
   uint32_t k = ref & AIR_R_KIND;
   if (k == AIR_R_GLOBAL)
      return i;
   i += AIR_COUNT(e->globals, struct air_global);
   if (k == AIR_R_FN)
      return i;
   i += AIR_COUNT(e->fns, struct air_fn);
   if (k == AIR_R_CONST)
      return i;
   i += AIR_COUNT(e->consts, struct air_const);
   if (k == AIR_R_ARG)
      return i;
   i += e->nargs;
   if (k == AIR_R_SLOT)
      return i;
   return i + AIR_COUNT(e->slots, uint32_t);
}

static void air_write_types(struct air_emit *e)
{
   uint32_t outer, i, n = AIR_COUNT(e->types, struct air_ty);
   uint32_t at = air_enter(e, 17 /* TYPE_BLOCK_NEW */, &outer);
   uint32_t r[2];

   air_rec(e, 1 /* NUMENTRY */, &n, 1);
   for (i = 0; i < n; i++)
   {
      const struct air_ty *t = AIR_AT(e->types, struct air_ty, i);
      uint32_t k;
      r[0] = t->a;
      r[1] = t->b;
      switch (t->kind)
      {
         case AIR_T_VOID:  air_rec(e, 2, r, 0);   break;
         case AIR_T_FLOAT: air_rec(e, 3, r, 0);   break;
         case AIR_T_HALF:  air_rec(e, 10, r, 0);  break;
         case AIR_T_META:  air_rec(e, 16, r, 0);  break;
         case AIR_T_INT:   air_rec(e, 7, r, 1);   break;
         case AIR_T_ARRAY: air_rec(e, 11, r, 2);  break;
         case AIR_T_VEC:   air_rec(e, 12, r, 2);  break;
         case AIR_T_PTR:
            r[0] = t->b;
            r[1] = t->a;
            air_rec(e, 8, r, 2);
            break;
         case AIR_T_OPAQUE:
            r[0] = 0;
            air_rec_str(e, 19 /* STRUCT_NAME */, t->name);
            air_rec(e, 6, r, 1);
            break;
         default:   /* a struct, packed or not, and a function */
            if (t->name)
               air_rec_str(e, 19, t->name);
            air_rec_begin(e, t->kind == AIR_T_FUNC ? 21 : t->name ? 20 : 18,
                  t->a + (t->kind == AIR_T_FUNC ? 2 : 1));
            if (t->kind == AIR_T_FUNC)
               air_vbr(e, 0, 6);
            air_vbr(e, t->b, 6);
            for (k = 0; k < t->a; k++)
               air_vbr(e, *AIR_AT(e->type_ops, uint32_t, t->ops + k), 6);
            break;
      }
   }
   air_leave(e, at, outer);
}

/* What Apple's compiler says of an entry point */
static const char *const air_fn_attrs[] =
{
   "correctly-rounded-divide-sqrt-fp-math", "false",
   "disable-tail-calls",          "false",
   "less-precise-fpmad",          "false",
   "no-infs-fp-math",             "true",
   "no-jump-tables",              "false",
   "no-nans-fp-math",             "true",
   "no-signed-zeros-fp-math",     "true",
   "no-trapping-math",            "true",
   "stack-protector-buffer-size", "8",
   "unsafe-fp-math",              "true",
   "use-soft-float",              "false"
};
#define AIR_FN_ATTRS (sizeof(air_fn_attrs) / sizeof(air_fn_attrs[0]))

/* The first groups are the functions' own, the next a texture or a sampler
 * as the first parameter, the next as the second, and the rest the entry
 * point's. */
static void air_write_attrs(struct air_emit *e)
{
   /* a count; nounwind 18, readnone 20, readonly 21, convergent 43, argmemonly 45 */
   static const uint8_t own[AIR_A_OWN][5] =
   {
      { 2, 43, 18, 0, 0 }, { 2, 18, 20, 0, 0 }, { 4, 45, 43, 18, 21 }, { 2, 43, 18, 0, 0 },
      { 3, 45, 18, 21, 0 }
#ifdef RSLC_EXTENDED
      , { 1, 18, 0, 0, 0 }
#endif
   };
   const uint32_t par = AIR_A_OWN + 1;
   uint32_t outer, i, k, g = par + 2, r[4 + AIR_MAX_ARGS];
   uint32_t at = air_enter(e, 10 /* PARAMATTR_GROUP */, &outer);
   for (i = 0; i < AIR_A_OWN; i++)
   {
      uint32_t n = 2 + 2 * own[i][0];
      if (!i)
         for (k = 0; k < AIR_FN_ATTRS; k += 2)
            n += 3 + (uint32_t)(strlen(air_fn_attrs[k]) + strlen(air_fn_attrs[k + 1]));
      air_rec_begin(e, 3, n);
      air_vbr(e, i + 1, 6);
      air_vbr(e, 0xFFFFFFFFu, 6);
      for (k = 0; k < own[i][0]; k++)
      {
         air_vbr(e, 0, 6);
         air_vbr(e, own[i][1 + k], 6);
      }
      if (!i)
         for (k = 0; k < AIR_FN_ATTRS; k++)
         {
            const char *s = air_fn_attrs[k];
            if (!(k & 1))
               air_vbr(e, 4, 6);
            while (*s)
               air_vbr(e, (uint8_t)*s++, 6);
            air_vbr(e, 0, 6);
         }
   }
   /* nocapture 11, readonly 21 */
   for (i = 0; i < e->nargs + 2; i++)
   {
      if (i >= 2 && !e->args[i - 2].ptr)
         continue;
      r[0] = i < 2 ? par + i : g++;
      r[1] = i < 2 ? 1 + i : i - 1;
      r[2] = 0;
      r[3] = 11;
      r[4] = 0;
      r[5] = 21;
      air_rec(e, 3, r, i >= 2 && e->args[i - 2].ptr == 2 ? 4 : 6);
   }
   air_leave(e, at, outer);
   at   = air_enter(e, 9 /* PARAMATTR */, &outer);
   r[0] = 1;
   for (i = par + 2, k = 1; i < g; i++)
      r[k++] = i;
   air_rec(e, 2, r, k);
   for (i = 2; i <= AIR_A_OWN; i++)
   {
      r[0] = i;
      r[1] = par;
      r[2] = par + 1;
      air_rec(e, 2, r, i == AIR_A_SAMPLE ? 3 : i == AIR_A_TEX ? 2 : 1);
   }
   air_leave(e, at, outer);
}

static void air_write_consts(struct air_emit *e)
{
   uint32_t outer, i, k, n = AIR_COUNT(e->consts, struct air_const);
   uint32_t type = 0xFFFFFFFFu;
   uint32_t at   = air_enter(e, 11 /* CONSTANTS */, &outer);
   for (i = 0; i < n; i++)
   {
      const struct air_const *c = AIR_AT(e->consts, struct air_const, i);
      if (c->type != type)
      {
         type = c->type;
         air_rec(e, 1 /* SETTYPE */, &type, 1);
      }
      switch (c->kind)
      {
         case AIR_C_NULL:
            air_rec(e, 2, NULL, 0);
            break;
         case AIR_C_UNDEF:
            air_rec(e, 3, NULL, 0);
            break;
         case AIR_C_INT:
            /* the magnitude and, lowest, the sign */
            air_rec_begin(e, 4, 1);
            if (type == e->t_i1)
               air_vbr(e, c->v ? 3 : 0, 6);   /* one bit that is set is -1 */
            else if (c->v < 0x80000000u)
               air_vbr(e, c->v << 1, 6);
            else if (c->v != 0x80000000u)
               air_vbr(e, ((0u - c->v) << 1) | 1, 6);
            else
            {
               /* 2^32 + 1, five bits at a time */
               air_bits(e, 0x20 | 1, 6);
               for (k = 0; k < 5; k++)
                  air_bits(e, 0x20, 6);
               air_bits(e, 4, 6);
            }
            break;
         case AIR_C_FLOAT:
            air_rec(e, 6, &c->v, 1);
            break;
         default:
            air_rec_begin(e, 7 /* AGGREGATE */, c->n);
            for (k = 0; k < c->n; k++)
               air_vbr(e, air_num(e, *AIR_AT(e->const_ops, uint32_t, c->v + k)), 6);
            break;
      }
   }
   air_leave(e, at, outer);
}

static void air_write_md(struct air_emit *e)
{
   uint32_t outer, i = 0, n = AIR_COUNT(e->md, uint32_t);
   uint32_t at = air_enter(e, 15 /* METADATA */, &outer);
   while (i < n && e->ok)
   {
      const uint32_t *m = AIR_AT(e->md, uint32_t, i);
      if (m[0] == 2)
      {
         uint32_t r[2];
         r[0] = m[2];
         r[1] = air_num(e, m[3]);
         air_rec(e, 2, r, 2);
      }
      else
         air_rec(e, m[0], m + 2, m[1]);
      i += 2 + m[1];
   }
   air_leave(e, at, outer);
}

static uint32_t air_log2(uint32_t v)
{
   uint32_t n = 0;
   while (v > 1)
   {
      v >>= 1;
      n++;
   }
   return n;
}

static void air_write_code(struct air_emit *e, uint32_t one)
{
   uint32_t outer, i, k, n = AIR_COUNT(e->code, uint32_t);
   uint32_t at   = air_enter(e, 12 /* FUNCTION */, &outer);
   uint32_t next = AIR_COUNT(e->globals, struct air_global) + AIR_COUNT(e->fns, struct air_fn)
      + AIR_COUNT(e->consts, struct air_const) + e->nargs;
   uint32_t r[16];
#define AIR_REL(ref) (next - air_num(e, (ref)))
#define AIR_BB(l) (AIR_AT(e->labels, struct air_label, (l) - 1)->at - 1)

   air_rec(e, 1 /* DECLAREBLOCKS */, &e->nblocks, 1);
   for (i = 0; i < AIR_COUNT(e->slots, uint32_t); i++)
   {
      r[0] = *AIR_AT(e->slots, uint32_t, i);
      r[1] = e->t_i32;
      r[2] = air_num(e, one);
      r[3] = 5 | (1u << 6);   /* to 16 bytes, the type given */
      air_rec(e, 19, r, 4);
      next++;
   }
   for (i = 0; i < n && e->ok; )
   {
      const uint32_t *h = AIR_AT(e->code, uint32_t, i);
      const uint32_t *o = h + AIR_I_HDR;
      uint32_t op  = h[0] & 0xFF;
      uint32_t cnt = h[0] >> 8;
      i += AIR_I_HDR + cnt;
      switch (op)
      {
         case AIR_I_BIN:
            k    = air_scalar(e, h[2]);
            r[0] = AIR_REL(o[0]);
            r[1] = AIR_REL(o[1]);
            r[2] = h[1];
            r[3] = 31;   /* fast */
            air_rec(e, 2, r, k == e->t_float || k == e->t_half ? 4 : 3);
            break;
         case AIR_I_CAST:
            r[0] = AIR_REL(o[0]);
            r[1] = h[2];
            r[2] = h[1];
            air_rec(e, 3, r, 3);
            break;
         case AIR_I_CMP:
            r[0] = AIR_REL(o[0]);
            r[1] = AIR_REL(o[1]);
            r[2] = h[1];
            air_rec(e, 28, r, 3);
            break;
         case AIR_I_SELECT:
         case AIR_I_INE:
         case AIR_I_SHUF:
            r[0] = AIR_REL(o[0]);
            r[1] = AIR_REL(o[1]);
            r[2] = AIR_REL(o[2]);
            air_rec(e, op == AIR_I_SELECT ? 29 : op == AIR_I_INE ? 7 : 8, r, 3);
            break;
         case AIR_I_CALL:
            r[0] = h[1] & 0xFF;
            r[1] = 1u << 15;   /* the C convention, the type given */
            r[2] = h[1] >> 8;
            for (k = 0; k < cnt; k++)
               r[3 + k] = AIR_REL(o[k]);
            air_rec(e, 34, r, 3 + cnt);
            break;
         case AIR_I_LOAD:
            r[0] = AIR_REL(o[0]);
            r[1] = h[2];
            r[2] = air_log2(h[1]) + 1;
            r[3] = 0;
            air_rec(e, 20, r, 4);
            break;
         case AIR_I_STORE:
            r[0] = AIR_REL(o[0]);
            r[1] = AIR_REL(o[1]);
            r[2] = air_log2(h[1]) + 1;
            r[3] = 0;
            air_rec(e, 44, r, 4);
            break;
         case AIR_I_GEP:
            r[0] = 1;
            r[1] = h[1];
            for (k = 0; k < cnt; k++)
               r[2 + k] = AIR_REL(o[k]);
            air_rec(e, 43, r, 2 + cnt);
            break;
         case AIR_I_EXV:
            r[0] = AIR_REL(o[0]);
            r[1] = o[1];
            air_rec(e, 26, r, 2);
            break;
         case AIR_I_INV:
            r[0] = AIR_REL(o[0]);
            r[1] = AIR_REL(o[1]);
            r[2] = o[2];
            air_rec(e, 27, r, 3);
            break;
         case AIR_I_EXE:
            r[0] = AIR_REL(o[0]);
            r[1] = AIR_REL(o[1]);
            air_rec(e, 6, r, 2);
            break;
         case AIR_I_PHI:
            /* signed numbers, but all are of what came before */
            air_rec_begin(e, 16, 1 + cnt);
            air_vbr(e, h[2], 6);
            for (k = 0; k + 1 < cnt; k += 2)
            {
               air_vbr(e, AIR_REL(o[k]) << 1, 6);
               air_vbr(e, AIR_BB(o[k + 1]), 6);
            }
            break;
         case AIR_I_BR:
            r[0] = AIR_BB(o[0]);
            air_rec(e, 11, r, 1);
            break;
         case AIR_I_CONDBR:
            r[0] = AIR_BB(o[0]);
            r[1] = AIR_BB(o[1]);
            r[2] = AIR_REL(o[2]);
            air_rec(e, 11, r, 3);
            break;
         case AIR_I_SWITCH:
            air_rec_begin(e, 12, cnt + 1);
            air_vbr(e, e->t_i32, 6);
            air_vbr(e, AIR_REL(o[0]), 6);
            air_vbr(e, AIR_BB(o[1]), 6);
            for (k = 2; k + 1 < cnt; k += 2)
            {
               air_vbr(e, air_num(e, o[k]), 6);
               air_vbr(e, AIR_BB(o[k + 1]), 6);
            }
            break;
         default:   /* AIR_I_RET */
            r[0] = cnt ? AIR_REL(o[0]) : 0;
            air_rec(e, 10, r, cnt);
            break;
      }
      if (h[2] != e->t_void)
         next++;
   }
   air_leave(e, at, outer);
#undef AIR_REL
#undef AIR_BB
}

/* The module, in the wrapper bitcode for Apple's systems has */
static void air_write_module(struct air_emit *e, const char *triple)
{
   uint32_t outer, at, vst, i, n, r[15];
   uint32_t wrap[5];
   uint32_t one = air_ci(e, 1);   /* how many each place on the stack is of */

   memset(wrap, 0, sizeof(wrap));
   wrap[0] = 0x0B17C0DEu;
   wrap[2] = sizeof(wrap);
   wrap[4] = 0xFFFFFFFFu;
   air_put(e, &e->out, wrap, sizeof(wrap));

   e->width = 2;
   air_bits(e, 0xDEC04342u, 32);
   at = air_enter(e, 13 /* IDENTIFICATION */, &outer);
   air_rec_str(e, 1 /* STRING */, "rslc");
   r[0] = 0;
   air_rec(e, 2 /* EPOCH */, r, 1);
   air_leave(e, at, outer);

   at   = air_enter(e, 8 /* MODULE */, &outer);
   r[0] = 1;
   air_rec(e, 1 /* VERSION */, r, 1);
   air_write_attrs(e);
   air_write_types(e);
   air_rec_str(e, 2 /* TRIPLE */, triple);
   air_rec_str(e, 3 /* DATALAYOUT */, AIR_DATALAYOUT);
   n = AIR_COUNT(e->globals, struct air_global);
   for (i = 0; i < n && e->ok; i++)
   {
      const struct air_global *g = AIR_AT(e->globals, struct air_global, i);
      /* its address space with the type given, constant or not, internal, to
       * 16 bytes */
      r[0] = g->type;
      r[1] = (g->space << 2) | 2u | (g->space == 2);
      r[2] = air_num(e, g->init) + 1;
      r[3] = 3;
      r[4] = 5;
      r[5] = 0;
      air_rec(e, 7 /* GLOBALVAR */, r, 6);
   }
   for (i = 0; i < AIR_COUNT(e->fns, struct air_fn) && e->ok; i++)
   {
      const struct air_fn *f = AIR_AT(e->fns, struct air_fn, i);
      memset(r, 0, sizeof(r));
      r[0] = f->type;
      r[2] = i != 0;   /* all but the first are only declared */
      r[4] = f->attr;
      air_rec(e, 8 /* FUNCTION */, r, 15);
   }
   air_write_consts(e);
   air_write_md(e);
   vst = air_enter(e, 14 /* VALUE_SYMTAB */, &outer);
   for (i = 0; i < n + AIR_COUNT(e->fns, struct air_fn) && e->ok; i++)
   {
      char        g[12];
      const char *s;
      if (i < n)
      {
         /* k0, k1 ... */
         uint32_t v = i, d = 11;
         g[d] = '\0';
         do
         {
            g[--d] = (char)('0' + v % 10);
            v     /= 10;
         } while (v && d > 1);
         g[--d] = 'k';
         s      = g + d;
      }
      else
         s = AIR_AT(e->fns, struct air_fn, i - n)->name;
      air_rec_begin(e, 1 /* ENTRY */, 1 + (uint32_t)strlen(s));
      air_vbr(e, i, 6);
      while (*s)
         air_vbr(e, (uint8_t)*s++, 6);
   }
   air_leave(e, vst, outer);
   air_write_code(e, one);
   air_leave(e, at, 2);
   if (!e->ok)
      return;
   AIR_AT(e->out, uint32_t, 0)[3] = (uint32_t)(e->out.len - sizeof(wrap));
   r[0] = 0;
   while (e->ok && (e->out.len & 15))
      air_put(e, &e->out, r, 4);
}

/* ------------------------------------------------------------------ */
/* Places                                                              */
/* ------------------------------------------------------------------ */

static uint32_t air_rvalue(struct air_emit *e, uint32_t node);

/* The bits a scalar, vector or matrix folded to */
static uint32_t air_cval(struct air_emit *e, const struct rslc_type *t, const uint32_t *v,
      bool mem)
{
   uint32_t k[4], i, n, step;
   if (t->kind == RSLC_TY_SCALAR)
   {
      uint32_t ty = air_rtype(e, t, mem);
      if (t->base == RSLC_BASE_FLOAT)
         return air_const(e, ty, AIR_C_FLOAT, v[0], NULL, 0);
      return air_const(e, ty, AIR_C_INT, t->base == RSLC_BASE_BOOL ? v[0] != 0 : v[0], NULL, 0);
   }
   n    = t->kind == RSLC_TY_MAT ? t->cols : t->rows;
   step = t->kind == RSLC_TY_MAT ? t->rows : 1;
   for (i = 0; i < n && i < 4; i++)
      k[i] = air_cval(e, air_part(e, t, i), v + i * step, mem);
   return air_cagg(e, air_rtype(e, t, mem), k, i);
}

/* Whether the node is a constant, an array or a struct of them included */
static bool air_cnode_ok(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   struct rslc_cval cv;
   uint32_t i;
   if (!n->type)
      return false;
   if (air_flat(n->type) || n->type->kind == RSLC_TY_MAT)
      return rslc_const_eval(e->c, node, &cv);
   if (n->op == RSLC_OP_CONSTRUCT)
   {
      for (i = 0; i < rslc_list_len(e->c, n->b); i++)
         if (!air_cnode_ok(e, rslc_list_item(e->c, n->b, i)))
            return false;
      return true;
   }
   if (n->op == RSLC_OP_VAR)
   {
      const struct rslc_var *v = e->c->prog.vars[n->a];
      return v->storage == RSLC_ST_CONST && v->init && air_cnode_ok(e, v->init);
   }
   return false;
}

/* That constant; @mem: as it is within an array or a struct */
static uint32_t air_cnode(struct air_emit *e, uint32_t node, bool mem)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   struct rslc_cval cv;
   struct rslc_mark mark;
   uint32_t *k;
   uint32_t i, cnt, r;
   if (air_flat(n->type) || n->type->kind == RSLC_TY_MAT)
   {
      if (!rslc_const_eval(e->c, node, &cv))
         return air_fail(e, "air: internal: not a constant", NULL, n->line);
      return air_cval(e, n->type, cv.v, mem);
   }
   if (n->op == RSLC_OP_VAR)
      return air_cnode(e, e->c->prog.vars[n->a]->init, mem);
   cnt = rslc_list_len(e->c, n->b);
   rslc_scratch_mark(e->c, &mark);
   k = (uint32_t*)rslc_scratch_alloc(e->c, (cnt + 1) * sizeof(*k));
   if (!k)
   {
      e->ok = false;
      return 0;
   }
   for (i = 0; i < cnt; i++)
      k[i] = air_cnode(e, rslc_list_item(e->c, n->b, i), true);
   r = air_cagg(e, air_rtype(e, n->type, true), k, cnt);
   rslc_scratch_release(e->c, &mark);
   return r;
}

/* What the variable is, made on first use where it is a local, a global or
 * a constant */
static struct air_var *air_var(struct air_emit *e, const struct rslc_var *v)
{
   struct air_var *a = &e->vars[v->id];
   if (a->kind == AIR_V_NONE)
   {
      if (v->storage == RSLC_ST_CONST && v->init && !v->spec && air_cnode_ok(e, v->init))
      {
         a->ref  = air_cnode(e, v->init, false);
         a->kind = AIR_V_CONST;
      }
      else if (     v->storage == RSLC_ST_CONST || v->storage == RSLC_ST_LOCAL
            || v->storage == RSLC_ST_GLOBAL || v->storage == RSLC_ST_PARAM)
      {
         a->ref  = air_slot(e, air_rtype(e, v->type, true));
         a->kind = AIR_V_SLOT;
      }
#ifdef RSLC_EXTENDED
      else if (v->storage == RSLC_ST_SHARED)
      {
         struct air_global g;
         g.type  = air_rtype(e, v->type, true);
         g.init  = air_undef(e, g.type);
         g.space = 3;
         air_put(e, &e->globals, &g, sizeof(g));
         a->ref  = AIR_COUNT(e->globals, struct air_global) | AIR_R_GLOBAL;
         a->kind = AIR_V_SLOT;
      }
#endif
      else
         air_fail(e, "air: no form of this variable: ", v->name ? v->name->str : NULL, v->line);
   }
   return a;
}

/* The place of a part within the place of the whole; a struct's part is
 * a constant, @k */
static uint32_t air_gep(struct air_emit *e, uint32_t ptr, const struct rslc_type *t, uint32_t i,
      uint32_t k)
{
   uint32_t o[3], pt;
   uint32_t ty = air_tyof(e, ptr);
   if (!e->ok)
      return 0;
   pt   = air_rtype(e, air_part(e, t, t->kind == RSLC_TY_STRUCT ? k : 0), true);
   o[0] = ptr;
   o[1] = air_ci(e, 0);
   o[2] = i;
   pt   = air_ptr(e, pt, air_ty(e, ty)->a);
   return air_inst(e, AIR_I_GEP, air_ty(e, ty)->b, pt, o, 3);
}

/* A place that holds @v */
static uint32_t air_spill(struct air_emit *e, const struct rslc_type *t, uint32_t v)
{
   uint32_t p = air_slot(e, air_rtype(e, t, true));
   air_store(e, p, air_to_mem(e, t, v), 16);
   return p;
}

/* Whether the node names something that lies somewhere */
static bool air_placed(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   switch (n->op)
   {
      case RSLC_OP_VAR:
      {
         const struct rslc_var *v = e->c->prog.vars[n->a];
         if (v->storage == RSLC_ST_MEMBER || v->storage == RSLC_ST_BLOCK)
            return true;
         return air_var(e, v)->kind == AIR_V_SLOT;
      }
      case RSLC_OP_MEMBER:
      case RSLC_OP_INDEX:
      case RSLC_OP_SWIZZLE:
         return air_placed(e, n->a);
      default:
         return false;
   }
}

static void air_lv_var(struct air_emit *e, const struct rslc_var *v, struct air_lv *lv)
{
   const struct rslc_prog *pr = &e->c->prog;
   struct air_var *a;
   memset(lv, 0, sizeof(*lv));
   lv->t = v->type;
   if (v->storage == RSLC_ST_MEMBER || v->storage == RSLC_ST_BLOCK)
   {
      const struct rslc_blockdecl *b = &pr->blocks[v->block];
      lv->block  = true;
      lv->space  = 2;
#ifdef RSLC_EXTENDED
      if (b->buffer)
         lv->space = 1;
      lv->readonly = b->readonly;
#endif
      lv->std140 = b->std140;
      lv->ptr    = e->block_ptr[v->block];
      lv->t      = b->type;
      if (v->storage == RSLC_ST_MEMBER)
      {
         lv->t   = b->type->fields[v->member].type;
         lv->off = rslc_layout_field_offset(b->type, v->member, b->std140);
      }
      return;
   }
   a = air_var(e, v);
   if (a->kind == AIR_V_SLOT)
      lv->ptr = a->ref;
   else if (a->kind == AIR_V_CONST)
   {
      /* a table that is indexed is kept once, beside the code */
      if (!a->global)
      {
         struct air_global g;
         g.type = air_rtype(e, v->type, true);
         g.init = air_membool(v->type) ? air_cnode(e, v->init, true) : a->ref;
         g.space = 2;
         air_put(e, &e->globals, &g, sizeof(g));
         a->global = AIR_COUNT(e->globals, struct air_global) | AIR_R_GLOBAL;
      }
      lv->ptr = a->global;
   }
   else if (a->kind == AIR_V_VALUE)
      lv->ptr = air_spill(e, v->type, a->ref);
   else
      air_fail(e, "air: a sampler is no value", NULL, v->line);
}

static void air_lvalue(struct air_emit *e, uint32_t node, struct air_lv *lv)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   uint32_t i;

   switch (n->op)
   {
      case RSLC_OP_VAR:
         air_lv_var(e, e->c->prog.vars[n->a], lv);
         return;
      case RSLC_OP_MEMBER:
      case RSLC_OP_INDEX:
      {
         const struct rslc_type *bt = rslc_node_at(e->c, n->a)->type;
         struct rslc_cval cv;
         bool known = true;
         cv.v[0]    = n->b;
         if (n->op == RSLC_OP_INDEX)
            known = rslc_const_eval(e->c, n->b, &cv);
         air_lvalue(e, n->a, lv);
         i = known ? air_ci(e, cv.v[0]) : air_rvalue(e, n->b);
         if (!e->ok)
            return;
         if (bt->kind == RSLC_TY_VEC)
         {
            if (lv->comp)
               air_fail(e, "air: internal: a component of one", NULL, n->line);
            else if (known && cv.v[0] < 4)
            {
               lv->sw[0] = lv->n ? lv->sw[cv.v[0]] : (uint8_t)cv.v[0];
               lv->n     = 1;
            }
            else if (lv->n)
               air_fail(e, "air: a swizzle that is indexed and written", NULL, n->line);
            else
               lv->comp = i;
            return;
         }
         if (known && cv.v[0] >= air_parts(bt)
               && !(lv->block && bt->kind == RSLC_TY_ARRAY && !bt->array_len))
         {
            air_fail(e, "air: an index past the end", NULL, n->line);
            return;
         }
         if (!lv->block)
            lv->ptr = air_gep(e, lv->ptr, bt, i, cv.v[0]);
         else if (n->op == RSLC_OP_MEMBER)
            lv->off += rslc_layout_field_offset(bt, n->b, lv->std140);
         else
         {
            uint32_t al, sz, st;
            rslc_layout_of_type(bt, lv->std140, &al, &sz, &st);
            if (known)
               lv->off += cv.v[0] * st;
            else
            {
               i       = air_bin(e, AIR_MUL, i, air_ci(e, st));
               lv->dyn = lv->dyn ? air_bin(e, AIR_ADD, lv->dyn, i) : i;
            }
         }
         lv->t = n->type;
         return;
      }
      case RSLC_OP_SWIZZLE:
      {
         uint8_t  sw[4];
         unsigned cnt = n->aux & 3u;
         if (!cnt)
            cnt = 4;
         air_lvalue(e, n->a, lv);
         if (!e->ok)
            return;
         if (lv->comp || lv->t->kind != RSLC_TY_VEC)
         {
            if (lv->t->kind != RSLC_TY_SCALAR || cnt != 1)
               air_fail(e, "air: a swizzle of other than a vector is written", NULL, n->line);
            return;
         }
         memset(sw, 0, sizeof(sw));
         for (i = 0; i < cnt; i++)
         {
            sw[i] = (uint8_t)((n->aux >> (2 + 2 * i)) & 3u);
            if (lv->n)
               sw[i] = lv->sw[sw[i]];
         }
         memcpy(lv->sw, sw, sizeof(sw));
         lv->n = (uint8_t)cnt;
         return;
      }
      default:
         memset(lv, 0, sizeof(*lv));
         lv->t   = n->type;
         lv->ptr = air_spill(e, n->type, air_rvalue(e, node));
         return;
   }
}

/* The address of what lies @off bytes on, as a pointer to @ty */
static uint32_t air_block_at(struct air_emit *e, const struct air_lv *lv, uint32_t off, uint32_t ty)
{
   uint32_t o[2];
   o[0] = lv->ptr;
   o[1] = air_ci(e, off);
   if (lv->dyn)
      o[1] = off ? air_bin(e, AIR_ADD, lv->dyn, o[1]) : lv->dyn;
   return air_cast(e, AIR_BITCAST, air_inst(e, AIR_I_GEP, e->t_i8, air_ptr(e, e->t_i8, lv->space),
            o, 2), air_ptr(e, ty, lv->space));
}

/* What that address is a multiple of */
static uint32_t air_block_align(const struct air_lv *lv, uint32_t off)
{
   uint32_t align = lv->dyn && !lv->std140 ? 4 : 16;
   while (off & (align - 1))
      align >>= 1;
   return align;
}

/* A value of @t from a block's bytes, a matrix, an array or a struct a
 * part at a time */
static uint32_t air_load_block(struct air_emit *e, const struct air_lv *lv,
      const struct rslc_type *t, uint32_t off)
{
   uint32_t r, i, al, sz, st, ty;
   if (air_flat(t))
   {
      ty = air_vec(e, t->base == RSLC_BASE_FLOAT ? e->t_float : e->t_i32, t->rows);
      r  = air_load(e, air_block_at(e, lv, off, ty), air_block_align(lv, off));
      if (t->base == RSLC_BASE_BOOL)
         r = air_cmp(e, AIR_INE, r, air_null(e, ty));
      return r;
   }
   rslc_layout_of_type(t, lv->std140, &al, &sz, &st);
   r = air_undef(e, air_rtype(e, t, true));
   for (i = 0; i < air_parts(t) && e->ok; i++)
      r = air_set(e, t, r, i, air_load_block(e, lv, air_part(e, t, i),
               off + (t->kind == RSLC_TY_STRUCT ? rslc_layout_field_offset(t, i, lv->std140)
                  : i * st)));
   return r;
}

static uint32_t air_read(struct air_emit *e, const struct air_lv *lv)
{
   uint32_t r;
   if (!e->ok)
      return 0;
   if (lv->block)
      r = air_load_block(e, lv, lv->t, lv->off);
   else
      r = air_from_mem(e, lv->t, air_load(e, lv->ptr, air_alignof(lv->t)));
   if (lv->comp)
      return air_elem(e, r, lv->comp);
   return lv->n ? air_shuffle(e, r, lv->sw, lv->n) : r;
}

static void air_write(struct air_emit *e, const struct air_lv *lv, uint32_t v)
{
   uint32_t whole, i;
   if (!e->ok)
      return;
#ifdef RSLC_EXTENDED
   if (lv->block && lv->space == 1 && !lv->readonly && air_flat(lv->t))
   {
      /* only the components named: others may be another's to write */
      uint32_t base = lv->t->base == RSLC_BASE_FLOAT ? e->t_float : e->t_i32;
      uint32_t n    = lv->n;
      struct air_lv at = *lv;
      if (lv->t->base == RSLC_BASE_BOOL)
      {
         uint32_t t = air_vec(e, e->t_i32, air_width(e, air_tyof(e, v)));
         v = air_select(e, v, air_csplat(e, air_ci(e, 1), t), air_null(e, t));
      }
      if (lv->comp)
      {
         uint32_t step = air_bin(e, AIR_MUL, lv->comp, air_ci(e, 4));
         at.dyn    = lv->dyn ? air_bin(e, AIR_ADD, lv->dyn, step) : step;
         at.std140 = false;
         air_store(e, air_block_at(e, &at, lv->off, base), v, 4);
      }
      else if (n)
         for (i = 0; i < n; i++)
            air_store(e, air_block_at(e, lv, lv->off + 4u * lv->sw[i], base),
                  n == 1 ? v : air_elemi(e, v, i), 4);
      else
         air_store(e, air_block_at(e, lv, lv->off, air_tyof(e, v)), v,
               air_block_align(lv, lv->off));
      return;
   }
#endif
   if (lv->block || air_ty(e, air_tyof(e, lv->ptr))->a == 2)
   {
      air_fail(e, "air: a write to what is only read", NULL, 0);
      return;
   }
   if (lv->comp || lv->n)
   {
      struct air_lv all = *lv;
      all.comp = 0;
      all.n    = 0;
      whole    = air_read(e, &all);
      if (lv->comp)
         whole = air_insert(e, whole, v, lv->comp);
      for (i = 0; i < lv->n; i++)
         whole = air_insert(e, whole, lv->n == 1 ? v : air_elemi(e, v, i), air_ci(e, lv->sw[i]));
      v = whole;
   }
   air_store(e, lv->ptr, air_to_mem(e, lv->t, v), air_alignof(lv->t));
}

/* ------------------------------------------------------------------ */
/* Expressions                                                         */
/* ------------------------------------------------------------------ */

/* A scalar or vector of @from with components of @to */
static uint32_t air_to(struct air_emit *e, uint32_t v, const struct rslc_type *from,
      enum rslc_base to)
{
   enum rslc_base fb = (enum rslc_base)from->base;
   uint32_t t;
   if (fb == to || !e->ok)
      return v;
   t = air_vec(e, air_base(e, to), from->rows);
   if (to == RSLC_BASE_BOOL)
      return air_cmp(e, fb == RSLC_BASE_FLOAT ? AIR_UNE : AIR_INE, v, air_null(e, air_tyof(e, v)));
   if (fb == RSLC_BASE_BOOL)
      return air_select(e, v, air_csplat(e, to == RSLC_BASE_FLOAT ? air_cf(e, 1.0f) : air_ci(e, 1), t),
            air_null(e, t));
   if (to == RSLC_BASE_FLOAT)
      return air_convert(e, ".f", t, fb == RSLC_BASE_INT ? ".s" : ".u", v);
   if (fb == RSLC_BASE_FLOAT)
      return air_convert(e, to == RSLC_BASE_INT ? ".s" : ".u", t, ".f", v);
   return v;   /* the sign is the operation's, not the value's */
}

static uint32_t air_fadd(struct air_emit *e, uint32_t a, uint32_t b)
{
   return air_bin(e, AIR_ADD, a, b);
}

static uint32_t air_fsub(struct air_emit *e, uint32_t a, uint32_t b)
{
   return air_bin(e, AIR_SUB, a, b);
}

/* Either can be a scalar */
static uint32_t air_fmul(struct air_emit *e, uint32_t a, uint32_t b)
{
   uint32_t na = air_width(e, air_tyof(e, a)), nb = air_width(e, air_tyof(e, b));
   a = air_splat(e, a, nb);
   b = air_splat(e, b, na);
   return air_bin(e, AIR_MUL, a, b);
}

static uint32_t air_fdiv(struct air_emit *e, uint32_t a, uint32_t b)
{
   return air_bin(e, AIR_SDIV, a, b);
}

/* A float constant as wide as @like */
static uint32_t air_flike(struct air_emit *e, float f, uint32_t like)
{
   return air_csplat(e, air_cf(e, f), air_tyof(e, like));
}

static uint32_t air_neg(struct air_emit *e, uint32_t v)
{
   uint32_t t = air_tyof(e, v);
   if (air_scalar(e, t) != e->t_float)
      return air_bin(e, AIR_SUB, air_null(e, t), v);
   return air_fsub(e, air_csplat(e, air_const(e, e->t_float, AIR_C_FLOAT, 0x80000000u, NULL, 0), t),
         v);
}

static uint32_t air_dot(struct air_emit *e, uint32_t a, uint32_t b)
{
   uint32_t o[2];
   uint32_t t = air_tyof(e, a);
   if (air_width(e, t) == 1 || !e->ok)
      return air_fmul(e, a, b);
   o[0] = a;
   o[1] = b;
   return air_callfn(e, air_name(e, "air.dot", "", t), e->t_float, o, 2, AIR_A_PURE);
}

static uint32_t air_length(struct air_emit *e, uint32_t v)
{
   if (air_width(e, air_tyof(e, v)) == 1)
      return air_call(e, "air.fast_fabs", v, 0, 0);
   return air_call(e, "air.fast_sqrt", air_dot(e, v, v), 0, 0);
}

/* Whether every (or any) component of a bool vector is set */
static uint32_t air_reduce(struct air_emit *e, uint32_t v, bool all)
{
   uint32_t i, n = air_width(e, air_tyof(e, v));
   uint32_t r = air_elemi(e, v, 0);
   for (i = 1; i < n; i++)
      r = air_bin(e, all ? AIR_AND : AIR_OR, r, air_elemi(e, v, i));
   return r;
}

static uint32_t air_equal(struct air_emit *e, const struct rslc_type *t, uint32_t a, uint32_t b,
      bool ne)
{
   uint32_t i, r = 0;
   if (air_flat(t))
   {
      bool f = t->base == RSLC_BASE_FLOAT;
      r = air_cmp(e, ne ? (f ? AIR_UNE : AIR_INE) : (f ? AIR_OEQ : AIR_IEQ), a, b);
      return t->rows > 1 ? air_reduce(e, r, !ne) : r;
   }
   for (i = 0; i < air_parts(t) && e->ok; i++)
   {
      uint32_t x = air_equal(e, air_part(e, t, i), air_get(e, t, a, i), air_get(e, t, b, i), ne);
      r = r ? air_bin(e, ne ? AIR_OR : AIR_AND, r, x) : x;
   }
   return r;
}

static uint32_t air_columns(struct air_emit *e, const struct rslc_type *t, const uint32_t *cols)
{
   uint32_t i, r = air_undef(e, air_rtype(e, t, false));
   for (i = 0; i < t->cols; i++)
      r = air_set(e, t, r, i, cols[i]);
   return r;
}

/* A matrix's columns, each times a component of the vector, added up */
static uint32_t air_mat_vec(struct air_emit *e, const struct rslc_type *mt, uint32_t m, uint32_t v)
{
   uint32_t i, r = 0;
   for (i = 0; i < mt->cols; i++)
   {
      uint32_t x = air_fmul(e, air_get(e, mt, m, i), air_elemi(e, v, i));
      r = r ? air_fadd(e, r, x) : x;
   }
   return r;
}

static unsigned air_pred(enum rslc_base base, unsigned op)
{
   static const uint8_t p[3][4] =
   {
      { AIR_OLT, AIR_OGT, AIR_OLE, AIR_OGE },
      { AIR_SLT, AIR_SGT, AIR_SLE, AIR_SGE },
      { AIR_ULT, AIR_UGT, AIR_ULE, AIR_UGE }
   };
   return p[base == RSLC_BASE_FLOAT ? 0 : base == RSLC_BASE_INT ? 1 : 2][op - RSLC_BIN_LT];
}

/* A binary operation that evaluates both sides */
static uint32_t air_binary(struct air_emit *e, unsigned op, const struct rslc_type *ta, uint32_t a,
      const struct rslc_type *tb, uint32_t b, uint32_t line)
{
   bool f = ta->base == RSLC_BASE_FLOAT, s = ta->base == RSLC_BASE_INT;
   uint32_t cols[4], i;
   unsigned code;

   if (!e->ok)
      return 0;
   switch (op)
   {
      case RSLC_BIN_EQ:
      case RSLC_BIN_NE:
         return air_equal(e, ta, a, b, op == RSLC_BIN_NE);
      case RSLC_BIN_LT: case RSLC_BIN_GT: case RSLC_BIN_LE: case RSLC_BIN_GE:
         return air_cmp(e, air_pred((enum rslc_base)ta->base, op), a, b);
      case RSLC_BIN_AND:
      case RSLC_BIN_BAND:   code = AIR_AND; break;
      case RSLC_BIN_OR:
      case RSLC_BIN_BOR:    code = AIR_OR;  break;
      case RSLC_BIN_XOR:
      case RSLC_BIN_BXOR:   code = AIR_XOR; break;
      case RSLC_BIN_ADD:    code = AIR_ADD; break;
      case RSLC_BIN_SUB:    code = AIR_SUB; break;
      case RSLC_BIN_MUL:    code = AIR_MUL; break;
      case RSLC_BIN_DIV:    code = f || s ? AIR_SDIV : AIR_UDIV; break;
      case RSLC_BIN_MOD:    code = s ? AIR_SREM : AIR_UREM; break;
      case RSLC_BIN_LSHIFT: code = AIR_SHL; break;
      case RSLC_BIN_RSHIFT: code = s ? AIR_ASHR : AIR_LSHR; break;
      default:
         return air_fail(e, "air: no form of this operator", NULL, line);
   }

   if (ta->kind == RSLC_TY_MAT || tb->kind == RSLC_TY_MAT)
   {
      const struct rslc_type *mt = ta->kind == RSLC_TY_MAT ? ta : tb;
      if (op == RSLC_BIN_MUL && ta->kind == RSLC_TY_MAT && tb->kind == RSLC_TY_VEC)
         return air_mat_vec(e, ta, a, b);
      if (op == RSLC_BIN_MUL && ta->kind == RSLC_TY_VEC)
      {
         for (i = 0; i < tb->cols; i++)
            cols[i] = air_dot(e, a, air_get(e, tb, b, i));
         return air_build(e, cols, tb->cols);
      }
      if (op == RSLC_BIN_MUL && ta->kind == RSLC_TY_MAT && tb->kind == RSLC_TY_MAT)
      {
         const struct rslc_type *rt = rslc_type_basic(e->c, RSLC_TY_MAT, RSLC_BASE_FLOAT,
               ta->rows, tb->cols);
         if (!rt)
         {
            e->ok = false;
            return 0;
         }
         for (i = 0; i < tb->cols; i++)
            cols[i] = air_mat_vec(e, ta, a, air_get(e, tb, b, i));
         return air_columns(e, rt, cols);
      }
      /* a column at a time, a scalar in every component; divided by one is
       * times its reciprocal, as the source is printed */
      if (op == RSLC_BIN_DIV && tb->kind == RSLC_TY_SCALAR)
      {
         b    = air_fdiv(e, air_cf(e, 1.0f), b);
         code = AIR_MUL;
      }
      for (i = 0; i < mt->cols; i++)
      {
         uint32_t x = ta->kind == RSLC_TY_MAT ? air_get(e, ta, a, i) : air_splat(e, a, mt->rows);
         uint32_t y = tb->kind == RSLC_TY_MAT ? air_get(e, tb, b, i) : air_splat(e, b, mt->rows);
         cols[i] = air_bin(e, code, x, y);
      }
      return air_columns(e, mt, cols);
   }
   a = air_splat(e, a, tb->rows);
   b = air_splat(e, b, ta->rows);
   if (op == RSLC_BIN_LSHIFT || op == RSLC_BIN_RSHIFT)
      b = air_bin(e, AIR_AND, b, air_csplat(e, air_ci(e, 31), air_tyof(e, b)));
   return air_bin(e, code, a, b);
}

/* Whether the node can be evaluated for nothing, and does nothing */
static bool air_leaf(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   struct rslc_cval cv;
   return n->op == RSLC_OP_VAR || n->op == RSLC_OP_CONST || rslc_const_eval(e->c, node, &cv);
}

static bool air_trivial(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   if (air_leaf(e, node))
      return true;
   switch (n->op)
   {
      case RSLC_OP_UNARY:
         return n->aux == RSLC_UN_NOT && air_leaf(e, n->a);
      case RSLC_OP_BINARY:
         return ((n->aux >= RSLC_BIN_LT && n->aux <= RSLC_BIN_NE) || n->aux == RSLC_BIN_XOR)
            && air_leaf(e, n->a) && air_leaf(e, n->b);
      case RSLC_OP_MEMBER:
         return air_leaf(e, n->a);
      default:
         return false;
   }
}

static uint32_t air_logic(struct air_emit *e, const struct rslc_node *n)
{
   bool     is_and = n->aux == RSLC_BIN_AND;
   uint32_t a = air_rvalue(e, n->a), b, from, rhs, merge, end;
   if (air_trivial(e, n->b))
   {
      b = air_rvalue(e, n->b);
      return air_bin(e, is_and ? AIR_AND : AIR_OR, a, b);
   }
   from  = e->cur;
   rhs   = air_label(e);
   merge = air_label(e);
   air_condbr(e, a, is_and ? rhs : merge, is_and ? merge : rhs);
   air_place(e, rhs);
   b   = air_rvalue(e, n->b);
   end = e->cur;
   air_place(e, merge);
   return air_phi2(e, air_cb(e, !is_and), from, b, end);
}

static uint32_t air_ternary(struct air_emit *e, const struct rslc_node *n)
{
   uint32_t cond = air_rvalue(e, n->a), yes, no, merge, a, b, la, lb;
   if (air_flat(n->type) && air_leaf(e, n->b) && air_leaf(e, n->c))
   {
      a = air_rvalue(e, n->b);
      b = air_rvalue(e, n->c);
      return air_select(e, cond, a, b);
   }
   yes   = air_label(e);
   no    = air_label(e);
   merge = air_label(e);
   air_condbr(e, cond, yes, no);
   air_place(e, yes);
   a  = air_rvalue(e, n->b);
   la = e->cur;
   air_br(e, merge);
   air_place(e, no);
   b  = air_rvalue(e, n->c);
   lb = e->cur;
   air_place(e, merge);
   return air_phi2(e, a, la, b, lb);
}

/* The argument's components one after another, as @base */
static uint32_t air_flatten(struct air_emit *e, uint32_t node, enum rslc_base base, uint32_t *out,
      uint32_t max)
{
   const struct rslc_type *t = rslc_node_at(e->c, node)->type;
   uint32_t v = air_rvalue(e, node);
   uint32_t i, k = 0, c;
   if (t->kind == RSLC_TY_MAT)
   {
      const struct rslc_type *ct = air_part(e, t, 0);
      for (c = 0; c < t->cols && k < max; c++)
      {
         uint32_t col = air_to(e, air_get(e, t, v, c), ct, base);
         for (i = 0; i < t->rows && k < max; i++)
            out[k++] = air_elemi(e, col, i);
      }
      return k;
   }
   v = air_to(e, v, t, base);
   for (i = 0; i < t->rows && k < max; i++)
      out[k++] = air_elemi(e, v, i);
   return k;
}

static uint32_t air_construct(struct air_emit *e, const struct rslc_node *n)
{
   const struct rslc_type *t = n->type;
   const struct rslc_type *at;
   uint32_t nargs = rslc_list_len(e->c, n->b);
   uint32_t a0    = nargs ? rslc_list_item(e->c, n->b, 0) : 0;
   uint32_t comps[16], cols[4];
   uint32_t i, k, r, nc = 0;

   if (t->kind == RSLC_TY_STRUCT || t->kind == RSLC_TY_ARRAY)
   {
      r = air_undef(e, air_rtype(e, t, true));
      for (i = 0; i < nargs && e->ok; i++)
         r = air_set(e, t, r, i, air_rvalue(e, rslc_list_item(e->c, n->b, i)));
      return r;
   }
   if (!nargs)
      return air_fail(e, "air: a constructor of nothing", NULL, n->line);
   at = rslc_node_at(e->c, a0)->type;
   if (t->kind == RSLC_TY_MAT)
   {
      if (nargs == 1 && (at->kind == RSLC_TY_SCALAR || at->kind == RSLC_TY_MAT))
      {
         /* a diagonal, or what the two matrices share over one of ones */
         uint32_t v = air_rvalue(e, a0);
         if (at->kind == RSLC_TY_SCALAR)
            v = air_to(e, v, at, RSLC_BASE_FLOAT);
         for (i = 0; i < t->cols; i++)
         {
            uint32_t src = at->kind == RSLC_TY_MAT && i < at->cols ? air_get(e, at, v, i) : 0;
            for (k = 0; k < t->rows; k++)
               comps[k] = src && k < at->rows ? air_elemi(e, src, k)
                  : k != i ? air_cf(e, 0.0f) : at->kind == RSLC_TY_MAT ? air_cf(e, 1.0f) : v;
            cols[i] = air_build(e, comps, t->rows);
         }
         return air_columns(e, t, cols);
      }
      for (i = 0; i < nargs && nc < 16; i++)
         nc += air_flatten(e, rslc_list_item(e->c, n->b, i), RSLC_BASE_FLOAT, comps + nc, 16 - nc);
      if (nc < (uint32_t)t->cols * t->rows)
         return air_fail(e, "air: a matrix of too little", NULL, n->line);
      for (i = 0; i < t->cols; i++)
         cols[i] = air_build(e, comps + i * t->rows, t->rows);
      return air_columns(e, t, cols);
   }
   if (nargs == 1 && at->kind == RSLC_TY_SCALAR)
      return air_splat(e, air_to(e, air_rvalue(e, a0), at, (enum rslc_base)t->base), t->rows);
   if (nargs == 1 && at->kind == RSLC_TY_VEC && at->rows == t->rows)
      return air_to(e, air_rvalue(e, a0), at, (enum rslc_base)t->base);
   for (i = 0; i < nargs && nc < t->rows; i++)
      nc += air_flatten(e, rslc_list_item(e->c, n->b, i), (enum rslc_base)t->base, comps + nc,
            t->rows - nc);
   if (nc < t->rows)
      return air_fail(e, "air: a vector of too little", NULL, n->line);
   return air_build(e, comps, t->rows);
}

/* The determinant of the rows and columns @r and @c name */
static uint32_t air_minor(struct air_emit *e, uint32_t m[4][4], const uint8_t *r, const uint8_t *c,
      uint32_t n)
{
   uint32_t i, k, sum = 0;
   if (n == 1)
      return m[c[0]][r[0]];
   for (i = 0; i < n; i++)
   {
      uint8_t  rest[4];
      uint32_t x, j = 0;
      for (k = 0; k < n; k++)
         if (k != i)
            rest[j++] = c[k];
      x   = air_fmul(e, m[c[i]][r[0]], air_minor(e, m, r + 1, rest, n - 1));
      sum = !sum ? x : air_bin(e, (i & 1) ? AIR_SUB : AIR_ADD, sum, x);
   }
   return sum;
}

static uint32_t air_det_inverse(struct air_emit *e, const struct rslc_type *t, uint32_t v,
      bool inverse)
{
   static const uint8_t all[4] = { 0, 1, 2, 3 };
   uint32_t m[4][4], cols[4], part[4];
   uint32_t c, r, k, j, n = t->cols, d;
   for (c = 0; c < n; c++)
   {
      uint32_t col = air_get(e, t, v, c);
      for (r = 0; r < n; r++)
         m[c][r] = air_elemi(e, col, r);
   }
   d = air_minor(e, m, all, all, n);
   if (!inverse)
      return d;
   /* the adjugate over it */
   d = air_fdiv(e, air_cf(e, 1.0f), d);
   for (c = 0; c < n; c++)
   {
      for (r = 0; r < n; r++)
      {
         uint8_t  rr[4], cc[4];
         uint32_t x;
         for (k = 0, j = 0; k < n; k++)
            if (k != c)
               rr[j++] = (uint8_t)k;
         for (k = 0, j = 0; k < n; k++)
            if (k != r)
               cc[j++] = (uint8_t)k;
         x       = air_minor(e, m, rr, cc, n - 1);
         part[r] = ((r + c) & 1) ? air_neg(e, x) : x;
      }
      cols[c] = air_fmul(e, air_build(e, part, n), d);
   }
   return air_columns(e, t, cols);
}

/* The texture's argument, the sampler's being the next.  Of an array and an
 * index that is not known, @many is what it is, and the first's is given. */
static uint32_t air_texture(struct air_emit *e, uint32_t node, struct air_var *many)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
#ifdef RSLC_EXTENDED
   if (many)
      many->sel = many->count = 0;
   if (n->op == RSLC_OP_INDEX)
   {
      /* one of an array: a texture and a sampler each */
      const struct rslc_node *an = rslc_node_at(e->c, n->a);
      struct rslc_cval cv;
      if (an->op != RSLC_OP_VAR || e->vars[an->a].kind != AIR_V_SAMPLER)
         return air_fail(e, "air: no form of this sampler", NULL, n->line);
      if (!rslc_const_eval(e->c, n->b, &cv))
      {
         if (!many)
            return air_fail(e, "air: an image chosen as the stage runs", NULL, n->line);
         many->sel   = air_rvalue(e, n->b);
         many->count = an->type->array_len;
         return e->vars[an->a].ref;
      }
      if (cv.v[0] >= an->type->array_len)
         return air_fail(e, "air: an index past the end", NULL, n->line);
      return e->vars[an->a].ref + 2 * cv.v[0];
   }
   if (many && n->op == RSLC_OP_VAR && e->vars[n->a].sel)
      *many = e->vars[n->a];
#else
   (void)many;
#endif
   if (n->op == RSLC_OP_VAR && e->vars[n->a].kind == AIR_V_SAMPLER)
      return e->vars[n->a].ref;
   return air_fail(e, "air: no form of this sampler", NULL, n->line);
}

/* What the functions of a sampler's or an image's kind of texture are
 * called by; NULL for one there is no form of */
static const char *air_tex_kind(const struct rslc_type *t)
{
   switch (t->kind)
   {
      case RSLC_TY_SAMPLER2D:        return "texture_2d";
#ifdef RSLC_EXTENDED
      case RSLC_TY_IMAGE2D:          return "texture_2d";
      case RSLC_TY_IMAGE2DARRAY:
      case RSLC_TY_SAMPLER2DARRAY:   return "texture_2d_array";
      case RSLC_TY_SAMPLER2DMSARRAY: return "texture_2d_ms_array";
      case RSLC_TY_SAMPLERBUFFER:    return "texture_buffer_1d";
#endif
      default:                       return NULL;
   }
}

/* "air." @what "_" the kind @after */
static const char *air_tex_name(struct air_emit *e, const char *what, const char *kind,
      const char *after)
{
   char   buf[64];
   size_t a = strlen(what), b = strlen(kind), c = strlen(after);
   if (a + b + c + 5 > sizeof(buf))
      return "";
   memcpy(buf, "air.", 4);
   memcpy(buf + 4, what, a);
   buf[4 + a] = '_';
   memcpy(buf + 5 + a, kind, b);
   memcpy(buf + 5 + a + b, after, c);
   return air_str(e, buf, 5 + a + b + c);
}

/* A texture's width, height and, of an array, layers, as many as @n; @level
 * where it has levels, or 0 */
static uint32_t air_tex_size(struct air_emit *e, uint32_t tex, const char *kind, uint32_t level,
      uint32_t n)
{
   static const char *const what[3] = { "get_width", "get_height", "get_array_size" };
   uint32_t o[2], size[3], i;
   o[0] = tex;
   o[1] = level;
   for (i = 0; i < n; i++)
      size[i] = air_callfn(e, air_tex_name(e, what[i], kind, ""), e->t_i32, o,
            level && i < 2 ? 2 : 1, AIR_A_TEX);
   return air_build(e, size, n);
}

/* A call that samples, gathers or reads. From Metal 2.3 on it returns two
 * things together, the colour and whether the texture has memory there: the
 * colour is what is wanted. Without that Apple's compiler ends on it, or the
 * GPU hangs. */
static uint32_t air_texel(struct air_emit *e, const char *name, uint32_t rt, const uint32_t *o,
      uint32_t k, uint32_t attr)
{
   uint32_t of[2];
   if (!e->later || !e->ok)
      return air_callfn(e, name, rt, o, k, attr);
   of[0] = rt;
   of[1] = e->t_i8;
   of[0] = air_callfn(e, name, air_type(e, AIR_T_STRUCT, 2, 0, of, NULL), o, k, attr);
   of[1] = 0;
   return e->ok ? air_inst(e, AIR_I_EXV, 0, rt, of, 2) : 0;
}

/* A texture function of the texture whose argument is @tex */
static uint32_t air_texture_of(struct air_emit *e, const struct rslc_node *n, uint32_t tex,
      const uint32_t *arg, uint32_t nargs)
{
   static const uint8_t xy[2] = { 0, 1 };
   uint32_t bfn = n->a;
   const struct rslc_type *st = rslc_node_at(e->c, rslc_list_item(e->c, n->b, 0))->type;
   const char *sfx  = st->base == RSLC_BASE_INT ? ".s" : st->base == RSLC_BASE_UINT ? ".u" : "";
   const char *kind = air_tex_kind(st);
   uint32_t  rt    = air_vec(e, air_base(e, (enum rslc_base)st->base), 4);
   uint32_t  i2    = air_vec(e, e->t_i32, 2);
   uint32_t  o[10], k = 0, off = 0, lod = 0, uv = arg[1], layer = 0;
   bool      level = e->c->stage != RSLC_STAGE_FRAGMENT;   /* there is no implicit one */
   bool      array = false, plain = true;                  /* plain: it has levels */

#ifdef RSLC_EXTENDED
   array = st->kind == RSLC_TY_SAMPLER2DARRAY || st->kind == RSLC_TY_SAMPLER2DMSARRAY;
   plain = st->kind == RSLC_TY_SAMPLER2D || st->kind == RSLC_TY_SAMPLER2DARRAY;
#endif
   if (!e->ok)
      return 0;
   if (!kind)
      return air_fail(e, "air: no form of this sampler", NULL, n->line);
   o[k++] = tex;
   if (bfn == RSLC_BFN_TEXTURESIZE)
   {
#ifdef RSLC_EXTENDED
      if (st->kind == RSLC_TY_SAMPLERBUFFER)
         return air_tex_size(e, tex, kind, 0, 1);
#endif
      return air_tex_size(e, tex, kind, plain ? arg[1] : 0, array ? 3 : 2);
   }
   if (array)
   {
      /* the layer goes apart, rounded as GLSL has it */
      layer = air_elemi(e, uv, 2);
      uv    = air_shuffle(e, uv, xy, 2);
      if (bfn != RSLC_BFN_TEXELFETCH && bfn != RSLC_BFN_TEXELFETCHOFFSET)
         layer = air_convert(e, ".u", e->t_i32, ".f", air_call(e, "air.fast_rint", layer, 0, 0));
   }
   if (!plain && bfn != RSLC_BFN_TEXELFETCH)
      return air_fail(e, "air: no form of this builtin: ", rslc_bfn_name(bfn), n->line);
   switch (bfn)
   {
      case RSLC_BFN_TEXTUREQUERYLEVELS:
         return air_callfn(e, air_tex_name(e, "get_num_mip_levels", kind, ""), e->t_i32, o, 1,
               AIR_A_TEX);
      case RSLC_BFN_TEXELFETCH:
      case RSLC_BFN_TEXELFETCHOFFSET:
         o[k++] = nargs == 4 ? air_bin(e, AIR_ADD, uv, arg[3]) : uv;
         if (array)
            o[k++] = layer;
         if (nargs > 2)
            o[k++] = arg[2];   /* a level, or a sample */
         o[k++] = air_ci(e, plain ? 0 : 1);
         return air_texel(e, air_name(e, air_tex_name(e, "read", kind, ""), sfx, rt), rt, o, k,
               AIR_A_TEX);
      case RSLC_BFN_TEXTURE:
         if (nargs == 3)
            lod = arg[2];
         break;
      case RSLC_BFN_TEXTUREOFFSET:
         off = arg[2];
         if (nargs == 4)
            lod = arg[3];
         break;
      case RSLC_BFN_TEXTURELOD:
      case RSLC_BFN_TEXTURELODOFFSET:
         level = true;
         lod   = arg[2];
         if (nargs == 4)
            off = arg[3];
         break;
      case RSLC_BFN_TEXTUREPROJ:
      {
         uint32_t q;
         if (nargs == 3)
            lod = arg[2];
         q  = air_elemi(e, uv, air_width(e, air_tyof(e, uv)) - 1);
         uv = air_fdiv(e, air_shuffle(e, uv, xy, 2), air_splat(e, q, 2));
         break;
      }
      case RSLC_BFN_TEXTUREGRAD:
      case RSLC_BFN_TEXTUREGRADOFFSET:
         o[k++] = tex + 1;
         o[k++] = uv;
         if (array)
            o[k++] = layer;
         o[k++] = arg[2];
         o[k++] = arg[3];
         if (e->later)
            o[k++] = air_cf(e, 0.0f);   /* the least level it may take */
         o[k++] = air_cb(e, true);
         o[k++] = nargs == 5 ? arg[4] : air_null(e, i2);
         o[k++] = air_ci(e, 0);
         return air_texel(e, air_name(e, air_tex_name(e, "sample", kind, "_grad"), sfx, rt), rt,
               o, k, AIR_A_SAMPLE);
      case RSLC_BFN_TEXTUREGATHER:
      case RSLC_BFN_TEXTUREGATHEROFFSET:
      {
         uint32_t base = bfn == RSLC_BFN_TEXTUREGATHER ? 2 : 3;
         if (nargs > base && (arg[base] & AIR_R_KIND) != AIR_R_CONST)
            return air_fail(e, "air: textureGather component must be constant", NULL, n->line);
         o[k++] = tex + 1;
         o[k++] = uv;
         if (array)
            o[k++] = layer;
         o[k++] = air_cb(e, true);
         o[k++] = base == 3 ? arg[2] : air_null(e, i2);
         o[k++] = nargs > base ? arg[base] : air_ci(e, 0);
         o[k++] = air_ci(e, 0);
         return air_texel(e, air_name(e, air_tex_name(e, "gather", kind, ""), sfx, rt), rt, o, k,
               AIR_A_SAMPLE);
      }
      default:
         return air_fail(e, "air: no form of this builtin: ", rslc_bfn_name(bfn), n->line);
   }
   /* where the level is not the fragment's, a bias has nothing to add to */
   if (level && bfn != RSLC_BFN_TEXTURELOD && bfn != RSLC_BFN_TEXTURELODOFFSET)
      lod = 0;
   o[k++] = tex + 1;
   o[k++] = uv;
   if (array)
      o[k++] = layer;
   o[k++] = air_cb(e, true);
   o[k++] = off ? off : air_null(e, i2);
   o[k++] = air_cb(e, level);
   o[k++] = lod ? lod : air_cf(e, 0.0f);
   if (e->later)
      o[k++] = air_cf(e, 0.0f);   /* the least level it may take */
   o[k++] = air_ci(e, 0);
   return air_texel(e, air_name(e, air_tex_name(e, "sample", kind, ""), sfx, rt), rt, o, k,
         AIR_A_SAMPLE);
}

static uint32_t air_texture_op(struct air_emit *e, const struct rslc_node *n, const uint32_t *arg,
      uint32_t nargs)
{
   struct air_var many;
   uint32_t tex = air_texture(e, rslc_list_item(e->c, n->b, 0), &many);
#ifdef RSLC_EXTENDED
   if (e->ok && many.sel)
   {
      /* one of an array chosen as the stage runs: a branch to each, the
       * last also for an index past the end */
      uint32_t cnt = many.count, end = air_label(e), i, sel = many.sel;
      uint32_t *ops, *phi;
      struct rslc_mark mark;
      rslc_scratch_mark(e->c, &mark);
      ops = (uint32_t*)rslc_scratch_alloc(e->c, 4 * cnt * sizeof(*ops));
      if (!ops)
      {
         e->ok = false;
         return 0;
      }
      phi = ops + 2 * cnt;
      for (i = 0; i < cnt; i++)
      {
         /* the value, then the label; the last is where any other goes */
         uint32_t at = i + 1 < cnt ? 2 + 2 * i : 0;
         ops[at]     = i + 1 < cnt ? air_ci(e, i) : sel;
         ops[at + 1] = air_label(e);
      }
      for (i = 0; i < cnt && e->ok; i++)
         AIR_AT(e->labels, struct air_label, ops[2 * i + 1] - 1)->refs++;
      air_inst(e, AIR_I_SWITCH, 0, e->t_void, ops, 2 * cnt);
      e->cur = 0;
      for (i = 0; i < cnt && e->ok; i++)
      {
         air_place(e, ops[i + 1 < cnt ? 3 + 2 * i : 1]);
         phi[2 * i]     = air_texture_of(e, n, tex + 2 * i, arg, nargs);
         phi[2 * i + 1] = e->cur;
         air_br(e, end);
      }
      air_place(e, end);
      if (e->ok)
         sel = air_inst(e, AIR_I_PHI, 0, air_tyof(e, phi[0]), phi, 2 * cnt);
      rslc_scratch_release(e->c, &mark);
      return sel;
   }
#endif
   return e->ok ? air_texture_of(e, n, tex, arg, nargs) : 0;
}

#ifdef RSLC_EXTENDED
/* imageLoad, imageStore and imageSize */
static uint32_t air_image_op(struct air_emit *e, const struct rslc_node *n, const uint32_t *arg)
{
   static const uint8_t xy[2] = { 0, 1 };
   uint32_t node = rslc_list_item(e->c, n->b, 0);
   const struct rslc_type *t = rslc_node_at(e->c, node)->type;
   const char *sfx  = t->base == RSLC_BASE_INT ? ".s" : t->base == RSLC_BASE_UINT ? ".u" : "";
   const char *kind = air_tex_kind(t);
   bool     array = t->kind == RSLC_TY_IMAGE2DARRAY;
   uint32_t rt    = air_vec(e, air_base(e, (enum rslc_base)t->base), 4);
   uint32_t tex   = air_texture(e, node, NULL);
   uint32_t how   = t->rows == RSLC_IMG_WRITEONLY ? 2 : t->rows == RSLC_IMG_READONLY ? 1 : 3;
   uint32_t o[6], k = 0;
   if (!e->ok)
      return 0;
   if (!kind)
      return air_fail(e, "air: no form of this image", NULL, n->line);
   if (n->a == RSLC_BFN_IMAGESIZE)
      return air_tex_size(e, tex, kind, air_ci(e, 0), array ? 3 : 2);
   o[k++] = tex;
   o[k++] = array ? air_shuffle(e, arg[1], xy, 2) : arg[1];
   if (array)
      o[k++] = air_elemi(e, arg[1], 2);
   if (n->a == RSLC_BFN_IMAGESTORE)
      o[k++] = arg[2];
   o[k++] = air_ci(e, 0);
   o[k++] = air_ci(e, how);
   if (n->a == RSLC_BFN_IMAGESTORE)
      return air_callfn(e, air_name(e, air_tex_name(e, "write", kind, ""), sfx, rt), e->t_void, o,
            k, AIR_A_WRITE);
   return air_texel(e, air_name(e, air_tex_name(e, "read", kind, ""), sfx, rt), rt, o, k,
         AIR_A_TEX);
}

/* An atomic function of a storage buffer's member, what was there before */
static uint32_t air_atomic(struct air_emit *e, const struct rslc_node *n, uint32_t v)
{
   static const struct { uint16_t bfn; const char *is, *iu; } ops[] =
   {
      { RSLC_BFN_ATOMICADD, "add.s.i32", "add.u.i32" }, { RSLC_BFN_ATOMICMIN, "min.s.i32", "min.u.i32" },
      { RSLC_BFN_ATOMICMAX, "max.s.i32", "max.u.i32" }, { RSLC_BFN_ATOMICAND, "and.s.i32", "and.u.i32" },
      { RSLC_BFN_ATOMICOR, "or.s.i32", "or.u.i32" },    { RSLC_BFN_ATOMICXOR, "xor.s.i32", "xor.u.i32" },
      { RSLC_BFN_ATOMICEXCHANGE, "xchg.i32", "xchg.i32" }
   };
   struct air_lv lv;
   char     name[40];
   uint32_t o[5], i;
   air_lvalue(e, rslc_list_item(e->c, n->b, 0), &lv);
   if (!e->ok)
      return 0;
   for (i = 0; i < sizeof(ops) / sizeof(ops[0]) && ops[i].bfn != n->a; i++) ;
   if (i == sizeof(ops) / sizeof(ops[0]) || !lv.block || lv.space != 1 || lv.readonly || !air_flat(lv.t))
      return air_fail(e, "air: no form of this builtin: ", rslc_bfn_name(n->a), n->line);
   if (lv.comp)
   {
      uint32_t step = air_bin(e, AIR_MUL, lv.comp, air_ci(e, 4));
      lv.dyn = lv.dyn ? air_bin(e, AIR_ADD, lv.dyn, step) : step;
   }
   else if (lv.n)
      lv.off += 4u * lv.sw[0];
   strcpy(name, "air.atomic.global.");
   strcat(name, n->type->base == RSLC_BASE_INT ? ops[i].is : ops[i].iu);
   o[0] = air_block_at(e, &lv, lv.off, e->t_i32);
   o[1] = v;
   o[2] = air_ci(e, 0);   /* relaxed */
   o[3] = air_ci(e, 2);   /* among all of the device's threads */
   o[4] = air_cb(e, true);
   return air_callfn(e, air_strz(e, name), e->t_i32, o, 5, AIR_A_WRITE);
}

/* The functions that have no argument, or take none by its value */
static uint32_t air_extended(struct air_emit *e, const struct rslc_node *n, const uint32_t *a)
{
   switch (n->a)
   {
      case RSLC_BFN_IMAGELOAD:
      case RSLC_BFN_IMAGESTORE:
      case RSLC_BFN_IMAGESIZE:
         return air_image_op(e, n, a);
      case RSLC_BFN_SUBPASSLOAD:
      {
         const struct rslc_node *an = rslc_node_at(e->c, rslc_list_item(e->c, n->b, 0));
         if (an->op == RSLC_OP_VAR && e->vars[an->a].kind == AIR_V_VALUE)
            return e->vars[an->a].ref;
         break;
      }
      case RSLC_BFN_BARRIER:
      case RSLC_BFN_MEMORYBARRIERSHARED:
      case RSLC_BFN_GROUPMEMORYBARRIER:
      case RSLC_BFN_MEMORYBARRIER:
      case RSLC_BFN_MEMORYBARRIERBUFFER:
      case RSLC_BFN_MEMORYBARRIERIMAGE:
      {
         /* as threadgroup_barrier(): 1 buffers, 2 workgroup memory, 4 textures */
         uint32_t o[2];
         o[0] = air_ci(e, n->a == RSLC_BFN_MEMORYBARRIER ? 7 : n->a == RSLC_BFN_MEMORYBARRIERBUFFER
               ? 1 : n->a == RSLC_BFN_MEMORYBARRIERIMAGE ? 4 : 2);
         o[1] = air_ci(e, 1);
         return air_callfn(e, air_strz(e, "air.wg.barrier"), e->t_void, o, 2, AIR_A_QUAD);
      }
      case RSLC_BFN_SUBGROUPELECT:
         return air_callfn(e, air_strz(e, "air.simd_is_first"), e->t_i1, a, 0, AIR_A_QUAD);
      case RSLC_BFN_SUBGROUPMIN:
      case RSLC_BFN_SUBGROUPMAX:
      {
         uint32_t t = air_tyof(e, a[0]);
         const char *of = n->type->base == RSLC_BASE_INT ? ".s" : n->type->base == RSLC_BASE_UINT
            ? ".u" : "";
         return air_callfn(e, air_name(e, n->a == RSLC_BFN_SUBGROUPMIN ? "air.simd_min"
                  : "air.simd_max", of, t), t, a, 1, AIR_A_QUAD);
      }
      default:
         return air_atomic(e, n, a[1]);
   }
   return air_fail(e, "air: no form of this builtin: ", rslc_bfn_name(n->a), n->line);
}
#endif

/* @n parts of a word, bytes or shorts, that hold -1 or 0 to 1 */
static float air_pack_scale(uint32_t n, bool sgn)
{
   return sgn ? (n == 2 ? 32767.0f : 127.0f) : (n == 2 ? 65535.0f : 255.0f);
}

static uint32_t air_pack(struct air_emit *e, uint32_t v, uint32_t n, bool sgn)
{
   uint32_t i, r = 0, bits = 32 / n;
   v = air_call(e, "air.fast_clamp", v, air_flike(e, sgn ? -1.0f : 0.0f, v), air_flike(e, 1.0f, v));
   v = air_fmul(e, v, air_flike(e, air_pack_scale(n, sgn), v));
   v = air_convert(e, sgn ? ".s" : ".u", air_vec(e, e->t_i32, n), ".f",
         air_call(e, "air.fast_rint", v, 0, 0));
   for (i = 0; i < n; i++)
   {
      uint32_t x = air_elemi(e, v, i);
      if (sgn)
         x = air_bin(e, AIR_AND, x, air_ci(e, (1u << bits) - 1));
      if (i)
         x = air_bin(e, AIR_SHL, x, air_ci(e, i * bits));
      r = r ? air_bin(e, AIR_OR, r, x) : x;
   }
   return r;
}

static uint32_t air_unpack(struct air_emit *e, uint32_t v, uint32_t n, bool sgn)
{
   uint32_t s[4] = { 0, 0, 0, 0 }, i, bits = 32 / n;
   for (i = 0; i < n; i++)
      s[i] = air_bin(e, sgn ? AIR_ASHR : AIR_LSHR,
            air_bin(e, AIR_SHL, v, air_ci(e, 32 - bits * (i + 1))), air_ci(e, 32 - bits));
   v = air_convert(e, ".f", air_vec(e, e->t_float, n), sgn ? ".s" : ".u", air_build(e, s, n));
   v = air_fdiv(e, v, air_flike(e, air_pack_scale(n, sgn), v));
   return sgn ? air_call(e, "air.fast_fmax", v, air_flike(e, -1.0f, v), 0) : v;
}

/* Functions of Apple's that take one value, as GLSL's do */
static const struct
{
   uint16_t    bfn;
   const char *name;
} air_plain[] =
{
   { RSLC_BFN_SIN, "air.fast_sin" },     { RSLC_BFN_COS, "air.fast_cos" },
   { RSLC_BFN_TAN, "air.fast_tan" },     { RSLC_BFN_ASIN, "air.fast_asin" },
   { RSLC_BFN_ACOS, "air.fast_acos" },   { RSLC_BFN_ATAN, "air.fast_atan" },
   { RSLC_BFN_SINH, "air.fast_sinh" },   { RSLC_BFN_COSH, "air.fast_cosh" },
   { RSLC_BFN_TANH, "air.fast_tanh" },   { RSLC_BFN_ASINH, "air.fast_asinh" },
   { RSLC_BFN_ACOSH, "air.fast_acosh" }, { RSLC_BFN_ATANH, "air.fast_atanh" },
   { RSLC_BFN_EXP, "air.fast_exp" },     { RSLC_BFN_LOG, "air.fast_log" },
   { RSLC_BFN_EXP2, "air.fast_exp2" },   { RSLC_BFN_LOG2, "air.fast_log2" },
   { RSLC_BFN_SQRT, "air.fast_sqrt" },   { RSLC_BFN_INVERSESQRT, "air.fast_rsqrt" },
   { RSLC_BFN_FLOOR, "air.fast_floor" }, { RSLC_BFN_TRUNC, "air.fast_trunc" },
   { RSLC_BFN_ROUND, "air.fast_round" }, { RSLC_BFN_ROUNDEVEN, "air.fast_rint" },
   { RSLC_BFN_CEIL, "air.fast_ceil" },   { RSLC_BFN_FRACT, "air.fast_fract" },
   { RSLC_BFN_BITCOUNT, "air.popcount" },
   { RSLC_BFN_BITFIELDREVERSE, "air.reverse_bits" }
};

/* @bits ones: known when they are, for a count from 0 to 32 */
static uint32_t air_ones(struct air_emit *e, uint32_t bits, const struct rslc_cval *cv)
{
   uint32_t x;
   if (cv)
      return air_ci(e, cv->v[0] >= 32 ? 0xFFFFFFFFu : (1u << cv->v[0]) - 1);
   x = air_bin(e, AIR_SUB, air_bin(e, AIR_SHL, air_ci(e, 1), bits), air_ci(e, 1));
   return air_select(e, air_cmp(e, AIR_UGE, bits, air_ci(e, 32)), air_ci(e, 0xFFFFFFFFu), x);
}

/* bitfieldExtract and bitfieldInsert, by shifts, which the driver's
 * compiler has one instruction for */
static uint32_t air_bitfield(struct air_emit *e, const struct rslc_node *n, const uint32_t *a,
      bool sgn)
{
   struct rslc_cval off, cnt;
   bool     insert = n->a == RSLC_BFN_BITFIELDINSERT;
   uint32_t at = insert ? 2 : 1, t = air_tyof(e, a[0]), x, y;
   bool     k0 = rslc_const_eval(e->c, rslc_list_item(e->c, n->b, at), &off);
   bool     k1 = rslc_const_eval(e->c, rslc_list_item(e->c, n->b, at + 1), &cnt);
   if (insert)
   {
      uint32_t s = air_splat(e, a[2], air_width(e, t));
      if (k0 && off.v[0] >= 32)
         return a[0];
      x = air_splat(e, air_ones(e, a[3], k1 ? &cnt : NULL), air_width(e, t));
      y = air_bin(e, AIR_SHL, air_bin(e, AIR_AND, a[1], x), s);
      x = air_bin(e, AIR_XOR, air_bin(e, AIR_SHL, x, s), air_csplat(e, air_ci(e, 0xFFFFFFFFu), t));
      return air_bin(e, AIR_OR, air_bin(e, AIR_AND, a[0], x), y);
   }
   /* of no bits, wherever they are: by shifts it would be one of 32,
    * which is no value at all, and what is made of that is none either */
   if (k1 && !cnt.v[0])
      return air_null(e, t);
   if (k0 && k1)
   {
      uint32_t o = off.v[0], c = cnt.v[0];
      if (o < 32 && c <= 32 - o)
      {
         x = a[0];
         if (!sgn)
         {
            if (o)
               x = air_bin(e, AIR_LSHR, x, air_csplat(e, air_ci(e, o), t));
            return o + c == 32 ? x : air_bin(e, AIR_AND, x,
                  air_csplat(e, air_ci(e, (1u << c) - 1), t));
         }
         if (o + c < 32)
            x = air_bin(e, AIR_SHL, x, air_csplat(e, air_ci(e, 32 - o - c), t));
         return c == 32 ? x : air_bin(e, AIR_ASHR, x, air_csplat(e, air_ci(e, 32 - c), t));
      }
      return air_undef(e, t);   /* GLSL leaves it undefined */
   }
   /* up against the top, and down again; of no bits, nothing */
   y = air_bin(e, AIR_SUB, air_ci(e, 32), a[2]);
   x = air_splat(e, air_bin(e, AIR_SUB, y, a[1]), air_width(e, t));
   y = air_splat(e, y, air_width(e, t));
   x = air_bin(e, sgn ? AIR_ASHR : AIR_LSHR, air_bin(e, AIR_SHL, a[0], x), y);
   return air_select(e, air_cmp(e, AIR_IEQ, a[2], air_ci(e, 0)), air_null(e, t), x);
}

static uint32_t air_builtin(struct air_emit *e, const struct rslc_node *n)
{
   uint32_t bfn   = n->a;
   uint32_t nargs = n->b ? rslc_list_len(e->c, n->b) : 0;
   uint32_t a[6], i, x, y;
   const struct rslc_type *at[6];
   const struct rslc_type *t0;
   enum rslc_base base;
   bool f, s;

   memset(a, 0, sizeof(a));
#ifdef RSLC_EXTENDED
   if (bfn == RSLC_BFN_SUBGROUPELECT || (bfn >= RSLC_BFN_BARRIER && bfn <= RSLC_BFN_GROUPMEMORYBARRIER))
      return air_extended(e, n, a);
#endif
   if (nargs > 6 || !nargs)
      return air_fail(e, "air: no form of this builtin: ", rslc_bfn_name(bfn), n->line);
   for (i = 0; i < nargs; i++)
   {
      uint32_t an = rslc_list_item(e->c, n->b, i);
      at[i] = rslc_node_at(e->c, an)->type;
#ifdef RSLC_EXTENDED
      /* an atomic function takes its first by where it is */
      if (RSLC_TY_IS_IMAGE(at[i]->kind) || at[i]->kind == RSLC_TY_SUBPASSINPUT
            || (!i && bfn >= RSLC_BFN_ATOMICADD && bfn <= RSLC_BFN_ATOMICCOMPSWAP))
         continue;
#endif
      /* modf's second is written, not read */
      if (!RSLC_TY_IS_SAMPLER(at[i]->kind) && !(bfn == RSLC_BFN_MODF && i))
         a[i] = air_rvalue(e, an);
   }
   if (!e->ok)
      return 0;
   t0   = at[0];
   base = (enum rslc_base)t0->base;
   f    = base == RSLC_BASE_FLOAT;
   s    = base == RSLC_BASE_INT;
   if (bfn >= RSLC_BFN_TEXTURESIZE && bfn <= RSLC_BFN_TEXTUREGATHEROFFSET)
      return air_texture_op(e, n, a, nargs);
#ifdef RSLC_EXTENDED
   if (     (bfn >= RSLC_BFN_ATOMICADD && bfn <= RSLC_BFN_ATOMICCOMPSWAP)
         || (bfn >= RSLC_BFN_IMAGESTORE && bfn <= RSLC_BFN_SUBPASSLOAD)
         || bfn == RSLC_BFN_SUBGROUPMIN || bfn == RSLC_BFN_SUBGROUPMAX)
      return air_extended(e, n, a);
#endif

   /* a scalar among vectors is in every component */
   switch (bfn)
   {
      case RSLC_BFN_MOD: case RSLC_BFN_MIN: case RSLC_BFN_MAX: case RSLC_BFN_CLAMP:
      case RSLC_BFN_MIX: case RSLC_BFN_STEP: case RSLC_BFN_SMOOTHSTEP:
         if (n->type->kind == RSLC_TY_VEC)
            for (i = 0; i < nargs; i++)
               a[i] = air_splat(e, a[i], n->type->rows);
         break;
      default:
         break;
   }
   if (nargs == 1)
      for (i = 0; i < sizeof(air_plain) / sizeof(air_plain[0]); i++)
         if (air_plain[i].bfn == bfn)
            return air_call(e, air_plain[i].name, a[0], 0, 0);

   switch (bfn)
   {
      case RSLC_BFN_ATAN:
         return air_call(e, "air.fast_atan2", a[0], a[1], 0);
      case RSLC_BFN_POW:
      {
         /* the choice the printer makes of pow and powr */
         struct rslc_cval cv;
         bool pos = rslc_const_eval(e->c, rslc_list_item(e->c, n->b, 0), &cv);
         if (pos)
            for (i = 0; pos && i < rslc_ty_components(cv.type); i++)
               pos = cv.d[i] >= 0.0;
         return air_call(e, pos ? "air.fast_pow" : "air.fast_powr", a[0], a[1], 0);
      }
      case RSLC_BFN_RADIANS:
         return air_fmul(e, a[0], air_flike(e, 0.0174532924f, a[0]));
      case RSLC_BFN_DEGREES:
         return air_fmul(e, a[0], air_flike(e, 57.2957802f, a[0]));
      case RSLC_BFN_ABS:
         return air_call(e, f ? "air.fast_fabs" : "air.abs.s", a[0], 0, 0);
      case RSLC_BFN_SIGN:
      {
         uint32_t t = air_tyof(e, a[0]);
         if (f)
            return air_call(e, "air.sign", a[0], 0, 0);
         x = air_null(e, t);
         y = air_select(e, air_cmp(e, AIR_SLT, a[0], x), air_csplat(e, air_ci(e, 0xFFFFFFFFu), t), x);
         return air_select(e, air_cmp(e, AIR_SGT, a[0], x), air_csplat(e, air_ci(e, 1), t), y);
      }
      case RSLC_BFN_MOD:
         x = air_call(e, "air.fast_floor", air_fdiv(e, a[0], a[1]), 0, 0);
         return air_fsub(e, a[0], air_fmul(e, a[1], x));
      case RSLC_BFN_MODF:
      {
         struct air_lv lv;
         x = air_call(e, "air.fast_trunc", a[0], 0, 0);
         air_lvalue(e, rslc_list_item(e->c, n->b, 1), &lv);
         air_write(e, &lv, x);
         return air_fsub(e, a[0], x);
      }
      case RSLC_BFN_MIN:
         return air_call(e, f ? "air.fast_fmin" : s ? "air.min.s" : "air.min.u", a[0], a[1], 0);
      case RSLC_BFN_MAX:
         return air_call(e, f ? "air.fast_fmax" : s ? "air.max.s" : "air.max.u", a[0], a[1], 0);
      case RSLC_BFN_CLAMP:
         return air_call(e, f ? "air.fast_clamp" : s ? "air.clamp.s" : "air.clamp.u",
               a[0], a[1], a[2]);
      case RSLC_BFN_MIX:
         if (at[2]->base == RSLC_BASE_BOOL)
            return air_select(e, a[2], a[1], a[0]);
         return air_call(e, "air.mix", a[0], a[1], a[2]);
      case RSLC_BFN_STEP:
         return air_select(e, air_cmp(e, AIR_OLT, a[1], a[0]), air_flike(e, 0.0f, a[1]),
               air_flike(e, 1.0f, a[1]));
      case RSLC_BFN_SMOOTHSTEP:
         x = air_fsub(e, a[2], a[0]);
         x = air_fdiv(e, x, air_fsub(e, a[1], a[0]));
         x = air_call(e, "air.fast_clamp", x, air_flike(e, 0.0f, x), air_flike(e, 1.0f, x));
         y = air_fsub(e, air_flike(e, 3.0f, x), air_fmul(e, air_flike(e, 2.0f, x), x));
         return air_fmul(e, air_fmul(e, x, x), y);
      case RSLC_BFN_FINDLSB:
      case RSLC_BFN_FINDMSB:
      {
         /* the zeros under it or over it; -1 where there is none.  A
          * negative number's highest is its highest zero */
         uint32_t t = air_tyof(e, a[0]), none = air_csplat(e, air_ci(e, 0xFFFFFFFFu), t), o[2];
         bool lsb = bfn == RSLC_BFN_FINDLSB;
         x = a[0];
         if (!lsb && s)
            x = air_bin(e, AIR_XOR, x, air_bin(e, AIR_ASHR, x, air_csplat(e, air_ci(e, 31), t)));
         o[0] = x;
         o[1] = air_cb(e, false);
         y = air_callfn(e, air_name(e, lsb ? "air.ctz" : "air.clz", "", t), t, o, 2, AIR_A_PURE);
         if (!lsb)
            y = air_bin(e, AIR_SUB, air_csplat(e, air_ci(e, 31), t), y);
         return air_select(e, air_cmp(e, AIR_IEQ, x, air_null(e, t)), none, y);
      }
      case RSLC_BFN_BITFIELDEXTRACT:
      case RSLC_BFN_BITFIELDINSERT:
         return air_bitfield(e, n, a, s);
      case RSLC_BFN_FMA:
         return air_call(e, "air.fma", a[0], a[1], a[2]);
      case RSLC_BFN_ISNAN:
         return air_cmp(e, AIR_UNO, a[0], a[0]);
      case RSLC_BFN_ISINF:
         x = air_const(e, e->t_float, AIR_C_FLOAT, 0x7F800000u, NULL, 0);
         return air_cmp(e, AIR_OEQ, air_call(e, "air.fast_fabs", a[0], 0, 0),
               air_csplat(e, x, air_tyof(e, a[0])));
      case RSLC_BFN_FLOATBITSTOINT: case RSLC_BFN_FLOATBITSTOUINT:
      case RSLC_BFN_INTBITSTOFLOAT: case RSLC_BFN_UINTBITSTOFLOAT:
         return air_cast(e, AIR_BITCAST, a[0], air_rtype(e, n->type, false));
      case RSLC_BFN_PACKUNORM2X16:   return air_pack(e, a[0], 2, false);
      case RSLC_BFN_PACKSNORM2X16:   return air_pack(e, a[0], 2, true);
      case RSLC_BFN_PACKUNORM4X8:    return air_pack(e, a[0], 4, false);
      case RSLC_BFN_PACKSNORM4X8:    return air_pack(e, a[0], 4, true);
      case RSLC_BFN_UNPACKUNORM2X16: return air_unpack(e, a[0], 2, false);
      case RSLC_BFN_UNPACKSNORM2X16: return air_unpack(e, a[0], 2, true);
      case RSLC_BFN_UNPACKUNORM4X8:  return air_unpack(e, a[0], 4, false);
      case RSLC_BFN_UNPACKSNORM4X8:  return air_unpack(e, a[0], 4, true);
      case RSLC_BFN_PACKHALF2X16:
         x = air_convert(e, ".f", air_vec(e, e->t_half, 2), ".f", a[0]);
         return air_cast(e, AIR_BITCAST, x, e->t_i32);
      case RSLC_BFN_UNPACKHALF2X16:
         x = air_cast(e, AIR_BITCAST, a[0], air_vec(e, e->t_half, 2));
         return air_convert(e, ".f", air_vec(e, e->t_float, 2), ".f", x);
      case RSLC_BFN_LENGTH:
         return air_length(e, a[0]);
      case RSLC_BFN_DISTANCE:
         return air_length(e, air_fsub(e, a[0], a[1]));
      case RSLC_BFN_DOT:
         return air_dot(e, a[0], a[1]);
      case RSLC_BFN_NORMALIZE:
         if (t0->kind == RSLC_TY_SCALAR)
            return air_call(e, "air.sign", a[0], 0, 0);
         return air_fmul(e, a[0], air_call(e, "air.fast_rsqrt", air_dot(e, a[0], a[0]), 0, 0));
      case RSLC_BFN_CROSS:
      {
         static const uint8_t yzx[3] = { 1, 2, 0 }, zxy[3] = { 2, 0, 1 };
         x = air_shuffle(e, a[0], yzx, 3);
         x = air_fmul(e, x, air_shuffle(e, a[1], zxy, 3));
         y = air_shuffle(e, a[0], zxy, 3);
         y = air_fmul(e, y, air_shuffle(e, a[1], yzx, 3));
         return air_fsub(e, x, y);
      }
      case RSLC_BFN_FACEFORWARD:
         x = air_cmp(e, AIR_OLT, air_dot(e, a[2], a[1]), air_cf(e, 0.0f));
         return air_select(e, x, a[0], air_neg(e, a[0]));
      case RSLC_BFN_REFLECT:
         x = air_fmul(e, air_cf(e, 2.0f), air_dot(e, a[1], a[0]));
         return air_fsub(e, a[0], air_fmul(e, a[1], x));
      case RSLC_BFN_REFRACT:
      {
         uint32_t d = air_dot(e, a[1], a[0]), one = air_cf(e, 1.0f), k;
         k = air_fsub(e, one, air_fmul(e, d, d));
         k = air_fsub(e, one, air_fmul(e, air_fmul(e, a[2], a[2]), k));
         x = air_fadd(e, air_fmul(e, a[2], d), air_call(e, "air.fast_sqrt", k, 0, 0));
         x = air_fmul(e, a[1], x);
         x = air_fsub(e, air_fmul(e, a[0], a[2]), x);
         return air_select(e, air_cmp(e, AIR_OLT, k, air_cf(e, 0.0f)),
               air_null(e, air_tyof(e, x)), x);
      }
      case RSLC_BFN_MATRIXCOMPMULT:
      case RSLC_BFN_TRANSPOSE:
      case RSLC_BFN_OUTERPRODUCT:
      {
         uint32_t cols[4], in[4], k;
         for (i = 0; bfn == RSLC_BFN_TRANSPOSE && i < t0->cols; i++)
            in[i] = air_get(e, t0, a[0], i);
         for (i = 0; i < n->type->cols; i++)
         {
            if (bfn == RSLC_BFN_TRANSPOSE)
            {
               uint32_t c[4];
               for (k = 0; k < t0->cols; k++)
                  c[k] = air_elemi(e, in[k], i);
               cols[i] = air_build(e, c, t0->cols);
            }
            else if (bfn == RSLC_BFN_OUTERPRODUCT)
               cols[i] = air_fmul(e, a[0], air_elemi(e, a[1], i));
            else
            {
               x       = air_get(e, t0, a[0], i);
               cols[i] = air_fmul(e, x, air_get(e, t0, a[1], i));
            }
         }
         return air_columns(e, n->type, cols);
      }
      case RSLC_BFN_DETERMINANT:
      case RSLC_BFN_INVERSE:
         return air_det_inverse(e, t0, a[0], bfn == RSLC_BFN_INVERSE);
      case RSLC_BFN_LESSTHAN:
         return air_cmp(e, air_pred(base, RSLC_BIN_LT), a[0], a[1]);
      case RSLC_BFN_LESSTHANEQUAL:
         return air_cmp(e, air_pred(base, RSLC_BIN_LE), a[0], a[1]);
      case RSLC_BFN_GREATERTHAN:
         return air_cmp(e, air_pred(base, RSLC_BIN_GT), a[0], a[1]);
      case RSLC_BFN_GREATERTHANEQUAL:
         return air_cmp(e, air_pred(base, RSLC_BIN_GE), a[0], a[1]);
      case RSLC_BFN_EQUAL:
         return air_cmp(e, f ? AIR_OEQ : AIR_IEQ, a[0], a[1]);
      case RSLC_BFN_NOTEQUAL:
         return air_cmp(e, f ? AIR_UNE : AIR_INE, a[0], a[1]);
      case RSLC_BFN_ANY:
      case RSLC_BFN_ALL:
         return air_reduce(e, a[0], bfn == RSLC_BFN_ALL);
      case RSLC_BFN_NOT:
         return air_bin(e, AIR_XOR, a[0], air_csplat(e, air_cb(e, true), air_tyof(e, a[0])));
      case RSLC_BFN_DFDX: case RSLC_BFN_DFDXFINE: case RSLC_BFN_DFDXCOARSE:
         x = air_tyof(e, a[0]);
         return air_callfn(e, air_name(e, "air.dfdx", "", x), x, a, 1, AIR_A_QUAD);
      case RSLC_BFN_DFDY: case RSLC_BFN_DFDYFINE: case RSLC_BFN_DFDYCOARSE:
         x = air_tyof(e, a[0]);
         return air_callfn(e, air_name(e, "air.dfdy", "", x), x, a, 1, AIR_A_QUAD);
      case RSLC_BFN_FWIDTH: case RSLC_BFN_FWIDTHFINE: case RSLC_BFN_FWIDTHCOARSE:
      {
         uint32_t t = air_tyof(e, a[0]);
         x = air_callfn(e, air_name(e, "air.dfdx", "", t), t, a, 1, AIR_A_QUAD);
         y = air_callfn(e, air_name(e, "air.dfdy", "", t), t, a, 1, AIR_A_QUAD);
         x = air_call(e, "air.fast_fabs", x, 0, 0);
         return air_fadd(e, x, air_call(e, "air.fast_fabs", y, 0, 0));
      }
      default:
         break;
   }
   return air_fail(e, "air: no form of this builtin: ", rslc_bfn_name(bfn), n->line);
}

static void air_stmt(struct air_emit *e, uint32_t node);

/* The function's body where it is called: its parameters are copied in,
 * and out again to what was named. */
static uint32_t air_inline(struct air_emit *e, const struct rslc_node *n)
{
   const struct rslc_func *f = e->c->prog.funcs[n->a];
   uint32_t nargs   = rslc_list_len(e->c, n->b);
   uint32_t slot    = e->ret_slot, label = e->ret_label;
   struct rslc_mark mark;
   struct air_lv   *lv;
   struct air_var  *many;
   uint32_t        *v;
   uint32_t i, r = 0;

   if (e->depth >= AIR_MAX_DEPTH || !f->body)
      return air_fail(e, "air: calls too deep", NULL, n->line);
   rslc_scratch_mark(e->c, &mark);
   lv   = (struct air_lv*)rslc_scratch_alloc(e->c, (nargs + 1) * sizeof(*lv));
   many = (struct air_var*)rslc_scratch_alloc(e->c, (nargs + 1) * sizeof(*many));
   v    = (uint32_t*)rslc_scratch_alloc(e->c, (nargs + 1) * sizeof(*v));
   if (!lv || !many || !v)
   {
      e->ok = false;
      return 0;
   }
   for (i = 0; i < nargs && e->ok; i++)
   {
      const struct rslc_var *pv = f->params[i];
      uint32_t an = rslc_list_item(e->c, n->b, i);
      v[i] = 0;
      if (RSLC_TY_IS_SAMPLER(pv->type->kind))
         v[i] = air_texture(e, an, &many[i]);
      else if (pv->dir == RSLC_DIR_IN)
         v[i] = air_rvalue(e, an);
      else
      {
         air_lvalue(e, an, &lv[i]);
         if (pv->dir == RSLC_DIR_INOUT)
            v[i] = air_read(e, &lv[i]);
      }
   }
   /* every argument is evaluated before a parameter is written: one can
    * be a call of the same function */
   for (i = 0; i < nargs && e->ok; i++)
   {
      const struct rslc_var *pv = f->params[i];
      if (RSLC_TY_IS_SAMPLER(pv->type->kind))
      {
         e->vars[pv->id].kind  = AIR_V_SAMPLER;
         e->vars[pv->id].ref   = v[i];
         e->vars[pv->id].sel   = many[i].sel;
         e->vars[pv->id].count = many[i].count;
      }
      else if (v[i])
      {
         uint32_t p = air_var(e, pv)->ref;
         air_store(e, p, air_to_mem(e, pv->type, v[i]), air_alignof(pv->type));
      }
   }
   e->ret_slot  = f->ret->kind == RSLC_TY_VOID ? 0 : air_slot(e, air_rtype(e, f->ret, true));
   e->ret_label = air_label(e);
   e->depth++;
   air_stmt(e, f->body);
   e->depth--;
   air_place(e, e->ret_label);
   if (e->ret_slot)
      r = air_from_mem(e, f->ret, air_load(e, e->ret_slot, air_alignof(f->ret)));
   e->ret_slot  = slot;
   e->ret_label = label;
   for (i = 0; i < nargs && e->ok; i++)
   {
      const struct rslc_var *pv = f->params[i];
      if (pv->dir != RSLC_DIR_IN && !RSLC_TY_IS_SAMPLER(pv->type->kind))
      {
         struct air_lv from;
         air_lv_var(e, pv, &from);
         air_write(e, &lv[i], air_read(e, &from));
      }
   }
   rslc_scratch_release(e->c, &mark);
   return r;
}

/* ++ and -- */
static uint32_t air_step(struct air_emit *e, const struct rslc_node *n)
{
   const struct rslc_type *t = n->type;
   const struct rslc_type *ot = rslc_type_basic(e->c, RSLC_TY_SCALAR, (enum rslc_base)t->base, 1, 1);
   bool inc  = n->aux == RSLC_UN_PREINC || n->aux == RSLC_UN_POSTINC;
   bool post = n->aux == RSLC_UN_POSTINC || n->aux == RSLC_UN_POSTDEC;
   struct air_lv lv;
   uint32_t old, now;
   if (!ot)
   {
      e->ok = false;
      return 0;
   }
   air_lvalue(e, n->a, &lv);
   old = air_read(e, &lv);
   now = air_binary(e, inc ? RSLC_BIN_ADD : RSLC_BIN_SUB, t, old, ot,
         t->base == RSLC_BASE_FLOAT ? air_cf(e, 1.0f) : air_ci(e, 1), n->line);
   air_write(e, &lv, now);
   return post ? old : now;
}

static bool air_chained(const struct rslc_node *n)
{
   return n->op == RSLC_OP_BINARY && n->aux != RSLC_BIN_AND && n->aux != RSLC_BIN_OR;
}

/* a + b + c ... leans left, and can be long: from its far end, not one
 * inside another */
static uint32_t air_chain(struct air_emit *e, uint32_t node)
{
   uint32_t at, cnt = 0, r;
   uint32_t *chain;
   struct rslc_mark mark;
   for (at = node; air_chained(rslc_node_at(e->c, at)); at = rslc_node_at(e->c, at)->a)
      cnt++;
   rslc_scratch_mark(e->c, &mark);
   chain = (uint32_t*)rslc_scratch_alloc(e->c, cnt * sizeof(*chain));
   if (!chain)
   {
      e->ok = false;
      return 0;
   }
   cnt = 0;
   for (at = node; air_chained(rslc_node_at(e->c, at)); at = rslc_node_at(e->c, at)->a)
      chain[cnt++] = at;
   r = air_rvalue(e, at);
   while (cnt-- && e->ok)
   {
      const struct rslc_node *m = rslc_node_at(e->c, chain[cnt]);
      uint32_t b = air_rvalue(e, m->b);
      r = air_binary(e, m->aux, rslc_node_at(e->c, m->a)->type, r,
            rslc_node_at(e->c, m->b)->type, b, m->line);
   }
   rslc_scratch_release(e->c, &mark);
   return r;
}

static uint32_t air_rvalue(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   struct air_lv lv;
   uint32_t v, i;

   if (!e->ok)
      return 0;
   if (n->type && n->op != RSLC_OP_VAR && n->op != RSLC_OP_CALL && n->op != RSLC_OP_ASSIGN
         && (air_flat(n->type) || n->type->kind == RSLC_TY_MAT))
   {
      struct rslc_cval cv;
      if (rslc_const_eval(e->c, node, &cv))
         return air_cval(e, n->type, cv.v, false);
   }
   switch (n->op)
   {
      case RSLC_OP_VAR:
      {
         const struct rslc_var *var = e->c->prog.vars[n->a];
#ifdef RSLC_EXTENDED
         /* asked where it is read: a fragment discarded by then is one */
         if (var->storage == RSLC_ST_BUILTIN && var->builtin == RSLC_BI_HELPERINVOCATION)
            return air_callfn(e, air_strz(e, "air.simd_is_helper_thread"), e->t_i1, NULL, 0,
                  AIR_A_QUAD);
#endif
         if (var->storage != RSLC_ST_MEMBER && var->storage != RSLC_ST_BLOCK)
         {
            const struct air_var *a = air_var(e, var);
            if (a->kind == AIR_V_VALUE || a->kind == AIR_V_CONST)
               return a->ref;
         }
         air_lv_var(e, var, &lv);
         return air_read(e, &lv);
      }
      case RSLC_OP_SWIZZLE:
      {
         unsigned cnt = n->aux & 3u;
         uint8_t  sw[4];
         v = air_rvalue(e, n->a);
         if (!cnt)
            cnt = 4;
         if (rslc_node_at(e->c, n->a)->type->kind == RSLC_TY_SCALAR)
            return air_splat(e, v, cnt);
         for (i = 0; i < cnt; i++)
            sw[i] = (uint8_t)((n->aux >> (2 + 2 * i)) & 3u);
         return air_shuffle(e, v, sw, cnt);
      }
      case RSLC_OP_MEMBER:
      case RSLC_OP_INDEX:
      {
         const struct rslc_type *bt = rslc_node_at(e->c, n->a)->type;
         struct rslc_cval cv;
         if (bt->kind == RSLC_TY_VEC)
         {
            v = air_rvalue(e, n->a);
            return air_elem(e, v, air_rvalue(e, n->b));
         }
         if (!air_placed(e, n->a) && (n->op == RSLC_OP_MEMBER || rslc_const_eval(e->c, n->b, &cv)))
         {
            v = air_rvalue(e, n->a);
            i = n->op == RSLC_OP_MEMBER ? n->b : cv.v[0];
            if (i >= air_parts(bt))
               return air_fail(e, "air: an index past the end", NULL, n->line);
            return air_get(e, bt, v, i);
         }
         air_lvalue(e, node, &lv);
         return air_read(e, &lv);
      }
      case RSLC_OP_CALL:
         return air_inline(e, n);
      case RSLC_OP_BUILTIN:
         return air_builtin(e, n);
      case RSLC_OP_CONSTRUCT:
         return air_construct(e, n);
      case RSLC_OP_UNARY:
         switch (n->aux)
         {
            case RSLC_UN_NEG:
            {
               uint32_t cols[4];
               v = air_rvalue(e, n->a);
               if (n->type->kind != RSLC_TY_MAT)
                  return air_neg(e, v);
               for (i = 0; i < n->type->cols; i++)
                  cols[i] = air_neg(e, air_get(e, n->type, v, i));
               return air_columns(e, n->type, cols);
            }
            case RSLC_UN_NOT:
               v = air_rvalue(e, n->a);
               return air_bin(e, AIR_XOR, v, air_cb(e, true));
            case RSLC_UN_BITNOT:
               v = air_rvalue(e, n->a);
               return air_bin(e, AIR_XOR, v, air_csplat(e, air_ci(e, 0xFFFFFFFFu), air_tyof(e, v)));
            case RSLC_UN_PREINC: case RSLC_UN_PREDEC: case RSLC_UN_POSTINC: case RSLC_UN_POSTDEC:
               return air_step(e, n);
            default:
               break;
         }
         break;
      case RSLC_OP_BINARY:
         return air_chained(n) ? air_chain(e, node) : air_logic(e, n);
      case RSLC_OP_ASSIGN:
         if (n->aux == RSLC_BIN_NONE)
         {
            v = air_rvalue(e, n->b);
            air_lvalue(e, n->a, &lv);
         }
         else
         {
            uint32_t old;
            air_lvalue(e, n->a, &lv);
            old = air_read(e, &lv);
            v   = air_rvalue(e, n->b);
            v   = air_binary(e, n->aux, rslc_node_at(e->c, n->a)->type, old,
                  rslc_node_at(e->c, n->b)->type, v, n->line);
         }
         air_write(e, &lv, v);
         return v;
      case RSLC_OP_TERNARY:
         return air_ternary(e, n);
      case RSLC_OP_SEQ:
         air_rvalue(e, n->a);
         return air_rvalue(e, n->b);
      case RSLC_OP_CONVERT:
      {
         const struct rslc_type *ft = rslc_node_at(e->c, n->a)->type;
         v = air_rvalue(e, n->a);
         return air_flat(ft) ? air_to(e, v, ft, (enum rslc_base)n->type->base) : v;
      }
      default:
         break;
   }
   return air_fail(e, "air: no form of this expression", NULL, n->line);
}

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

static bool air_ctl_push(struct air_emit *e, uint32_t brk, uint32_t cont, uint32_t line)
{
   if (e->nctl == AIR_MAX_CTL)
   {
      air_fail(e, "air: loops too deep", NULL, line);
      return false;
   }
   e->ctl[e->nctl].brk  = brk;
   e->ctl[e->nctl].cont = cont;
   e->nctl++;
   return true;
}

static void air_loop(struct air_emit *e, const struct rslc_node *n)
{
   uint32_t init = 0, cond, iter = 0, body;
   uint32_t top = air_label(e), start = air_label(e), next = air_label(e), end = air_label(e);
   if (n->op == RSLC_OP_FOR)
   {
      init = rslc_list_item(e->c, n->b, 0);
      cond = rslc_list_item(e->c, n->b, 1);
      iter = rslc_list_item(e->c, n->b, 2);
      body = rslc_list_item(e->c, n->b, 3);
   }
   else
   {
      cond = n->op == RSLC_OP_DO ? n->b : n->a;
      body = n->op == RSLC_OP_DO ? n->a : n->b;
   }
   if (init)
      air_stmt(e, init);
   if (!air_ctl_push(e, end, next, n->line))
      return;
   air_place(e, top);
   if (n->op != RSLC_OP_DO && cond)
      air_condbr(e, air_rvalue(e, cond), start, end);
   air_place(e, start);
   if (body)
      air_stmt(e, body);
   air_place(e, next);
   if (e->cur)
   {
      if (iter)
         air_rvalue(e, iter);
      if (n->op == RSLC_OP_DO)
         air_condbr(e, air_rvalue(e, cond), top, end);
      else
         air_br(e, top);
   }
   e->nctl--;
   air_place(e, end);
}

static void air_switch(struct air_emit *e, const struct rslc_node *n)
{
   uint32_t cnt = n->b ? rslc_list_len(e->c, n->b) : 0;
   uint32_t end = air_label(e);
   uint32_t i, k = 0, no = 2;
   uint32_t *label, *ops;
   struct rslc_mark mark;
   uint32_t sel = air_rvalue(e, n->a);

   rslc_scratch_mark(e->c, &mark);
   label = (uint32_t*)rslc_scratch_alloc(e->c, (cnt + 1) * sizeof(*label));
   ops   = (uint32_t*)rslc_scratch_alloc(e->c, (2 * cnt + 2) * sizeof(*ops));
   if (!label || !ops)
   {
      e->ok = false;
      return;
   }
   ops[0] = sel;
   ops[1] = end;
   for (i = 0; i < cnt; i++)
   {
      const struct rslc_node *cs = rslc_node_at(e->c, rslc_list_item(e->c, n->b, i));
      if (cs->op != RSLC_OP_CASE)
         continue;
      label[k] = air_label(e);
      if (cs->a)
      {
         ops[no++] = air_rvalue(e, cs->a);
         ops[no++] = label[k];
      }
      else
         ops[1] = label[k];
      k++;
   }
   for (i = 1; i < no && e->ok; i += 2)
      AIR_AT(e->labels, struct air_label, ops[i] - 1)->refs++;
   air_inst(e, AIR_I_SWITCH, 0, e->t_void, ops, no);
   e->cur = 0;
   if (air_ctl_push(e, end, e->nctl ? e->ctl[e->nctl - 1].cont : 0, n->line))
   {
      for (i = 0, k = 0; i < cnt && e->ok; i++)
      {
         uint32_t st = rslc_list_item(e->c, n->b, i);
         if (rslc_node_at(e->c, st)->op == RSLC_OP_CASE)
            air_place(e, label[k++]);
         else
            air_stmt(e, st);
      }
      e->nctl--;
   }
   air_place(e, end);
   rslc_scratch_release(e->c, &mark);
}

static void air_stmt(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n = rslc_node_at(e->c, node);
   struct air_lv lv;
   uint32_t i;

   /* what nothing reaches is not written */
   if (!e->ok || !e->cur)
      return;
   switch (n->op)
   {
      case RSLC_OP_BLOCK:
         for (i = 0; n->b && i < rslc_list_len(e->c, n->b); i++)
            air_stmt(e, rslc_list_item(e->c, n->b, i));
         break;
      case RSLC_OP_DECL:
      {
         const struct rslc_var *v = e->c->prog.vars[n->a];
         if (v->init && air_var(e, v)->kind == AIR_V_SLOT)
         {
            i = air_rvalue(e, v->init);
            air_lv_var(e, v, &lv);
            air_write(e, &lv, i);
         }
         break;
      }
      case RSLC_OP_EXPR:
         air_rvalue(e, n->a);
         break;
      case RSLC_OP_IF:
      {
         uint32_t cond = air_rvalue(e, n->a);
         uint32_t yes  = air_label(e), end = air_label(e);
         uint32_t no   = n->c ? air_label(e) : end;
         air_condbr(e, cond, yes, no);
         air_place(e, yes);
         if (n->b)
            air_stmt(e, n->b);
         if (n->c)
         {
            air_br(e, end);
            air_place(e, no);
            air_stmt(e, n->c);
         }
         air_place(e, end);
         break;
      }
      case RSLC_OP_FOR:
      case RSLC_OP_WHILE:
      case RSLC_OP_DO:
         air_loop(e, n);
         break;
      case RSLC_OP_SWITCH:
         air_switch(e, n);
         break;
      case RSLC_OP_BREAK:
      case RSLC_OP_CONTINUE:
         i = !e->nctl ? 0 : n->op == RSLC_OP_BREAK ? e->ctl[e->nctl - 1].brk
            : e->ctl[e->nctl - 1].cont;
         if (i)
            air_br(e, i);
         else
            air_fail(e, "air: nothing to leave", NULL, n->line);
         break;
      case RSLC_OP_RETURN:
         if (n->a)
         {
            const struct rslc_type *t = rslc_node_at(e->c, n->a)->type;
            i = air_rvalue(e, n->a);
            if (e->ret_slot)
               air_store(e, e->ret_slot, air_to_mem(e, t, i), air_alignof(t));
         }
         air_br(e, e->ret_label);
         break;
      case RSLC_OP_DISCARD:
         /* nothing the stage writes is seen, but it goes on, as Metal's
          * own does */
         air_callfn(e, air_strz(e, "air.discard_fragment"), e->t_void, NULL, 0, AIR_A_QUAD);
         break;
      case RSLC_OP_CASE:
         break;
      default:
         air_fail(e, "air: no form of this statement", NULL, n->line);
         break;
   }
}

/* ------------------------------------------------------------------ */
/* The stage                                                           */
/* ------------------------------------------------------------------ */

/* Which variables and block members the reachable code reads: what the
 * reflection table says, of this as of the printers */
static void air_mark(struct air_emit *e, uint32_t node)
{
   const struct rslc_node *n;
   uint32_t i;
   if (!node)
      return;
   n = rslc_node_at(e->c, node);
   switch (n->op)
   {
      case RSLC_OP_CONST:
         return;
      case RSLC_OP_VAR:
      {
         const struct rslc_var *v = e->c->prog.vars[n->a];
         e->used[n->a] = 1;
         if (v->storage == RSLC_ST_MEMBER || v->storage == RSLC_ST_BLOCK)
            e->block_used[v->block] = 1;
         if (v->storage == RSLC_ST_MEMBER && e->active[v->block])
            e->active[v->block][v->member] = 1;
         else if (v->storage == RSLC_ST_BLOCK && e->active[v->block])
            memset(e->active[v->block], 1, e->c->prog.blocks[v->block].type->nfields);
         return;
      }
      case RSLC_OP_MEMBER:
      {
         const struct rslc_node *bn = rslc_node_at(e->c, n->a);
         if (bn->op == RSLC_OP_VAR && e->c->prog.vars[bn->a]->storage == RSLC_ST_BLOCK)
         {
            uint32_t b = e->c->prog.vars[bn->a]->block;
            e->block_used[b] = 1;
            if (e->active[b])
               e->active[b][n->b] = 1;
            return;
         }
         air_mark(e, n->a);
         return;
      }
      case RSLC_OP_DECL:
         air_mark(e, e->c->prog.vars[n->a]->init);
         return;
      case RSLC_OP_SWIZZLE: case RSLC_OP_CONVERT: case RSLC_OP_EXPR:
      case RSLC_OP_RETURN: case RSLC_OP_CASE:
         air_mark(e, n->a);
         return;
      case RSLC_OP_CALL: case RSLC_OP_BUILTIN: case RSLC_OP_CONSTRUCT:
      case RSLC_OP_BLOCK: case RSLC_OP_FOR: case RSLC_OP_SWITCH:
         if (n->op == RSLC_OP_SWITCH)
            air_mark(e, n->a);
         for (i = 0; n->b && i < rslc_list_len(e->c, n->b); i++)
            air_mark(e, rslc_list_item(e->c, n->b, i));
         return;
      default:
         air_mark(e, n->a);
         air_mark(e, n->b);
         air_mark(e, n->c);
         return;
   }
}

/* Metal's name of a scalar, vector or matrix */
static const char *air_msl_name(struct air_emit *e, const struct rslc_type *t)
{
   static const char *const base[] = { "void", "bool", "int", "uint", "float", "double" };
   char   buf[16];
   size_t n = strlen(base[t->base]);
   memcpy(buf, base[t->base], n);
   if (t->kind == RSLC_TY_MAT)
   {
      buf[n++] = (char)('0' + t->cols);
      buf[n++] = 'x';
   }
   if (t->kind != RSLC_TY_SCALAR)
      buf[n++] = (char)('0' + t->rows);
   return air_str(e, buf, n);
}

/* user(locn<n>), by which the stages meet */
static const char *air_locn(struct air_emit *e, uint32_t loc)
{
   char     buf[24], d[12];
   uint32_t n = 9, k = 0;
   memcpy(buf, "user(locn", 9);
   do
   {
      d[k++] = (char)('0' + loc % 10);
      loc   /= 10;
   } while (loc);
   while (k)
      buf[n++] = d[--k];
   buf[n++] = ')';
   return air_str(e, buf, n);
}

/* The parameters', or the outputs', metadata; an output's value */
struct air_io
{
   uint32_t nodes[AIR_MAX_ARGS];
   uint32_t types[AIR_MAX_ARGS];
   uint32_t vals[AIR_MAX_ARGS];
   uint32_t n;
};

/* A parameter of the entry point.  @m starts with its number. */
static uint32_t air_param(struct air_emit *e, uint32_t type, unsigned ptr, struct air_node *m)
{
   if (e->nargs == AIR_MAX_ARGS)
      return air_fail(e, "air: too many parameters", NULL, 0);
   m->n = 0;
   air_ni(e, m, e->nargs);
   e->args[e->nargs].type = type;
   e->args[e->nargs].ptr  = ptr;
   e->nargs++;
   return e->nargs | AIR_R_ARG;
}

static void air_named(struct air_emit *e, struct air_node *m, const char *type, const char *name)
{
   air_ns(e, m, "air.arg_type_name");
   air_ns(e, m, type);
   if (name)
   {
      air_ns(e, m, "air.arg_name");
      air_ns(e, m, name);
   }
}

/* Ends the node, a parameter's or an output's */
static void air_io_end(struct air_emit *e, struct air_io *io, struct air_node *m)
{
   if (io->n < AIR_MAX_ARGS)
      io->nodes[io->n++] = air_nend(e, m);
   else
      air_fail(e, "air: too many parameters", NULL, 0);
}

/* A stage input's parameters: an array, a matrix or a struct has one for
 * each vector in it, at locations one after another */
static void air_input(struct air_emit *e, struct air_io *io, const struct rslc_var *v,
      const struct rslc_type *t, uint32_t *loc)
{
   struct air_node m;
   uint32_t i;
   const char *name = v->name ? v->name->str : "in";
   if (!air_flat(t))
   {
      for (i = 0; i < air_parts(t) && e->ok; i++)
         air_input(e, io, v, air_part(e, t, i), loc);
      return;
   }
   if (t->base == RSLC_BASE_BOOL)
   {
      air_fail(e, "air: a bool between stages: ", name, v->line);
      return;
   }
   air_param(e, air_rtype(e, t, false), 0, &m);
   if (e->c->stage == RSLC_STAGE_VERTEX)
   {
      if (e->nattrs == AIR_MAX_ATTRS)
      {
         air_fail(e, "air: too many attributes", NULL, v->line);
         return;
      }
      /* MTLDataType: a float is 3, an int 29, a uint 33, the vectors after each */
      e->attrs[e->nattrs].name = name;
      e->attrs[e->nattrs].loc  = *loc;
      e->attrs[e->nattrs].kind = (t->base == RSLC_BASE_FLOAT ? 3u : t->base == RSLC_BASE_INT ? 29u
            : 33u) + t->rows - 1u;
      e->nattrs++;
      air_ns(e, &m, "air.vertex_input");
      air_ns(e, &m, "air.location_index");
      air_ni(e, &m, *loc);
      air_ni(e, &m, 1);
      air_ns(e, &m, "generated(__air_placeholder__)");
   }
   else
   {
      air_ns(e, &m, "air.fragment_input");
      air_ns(e, &m, air_locn(e, *loc));
      if (v->interp == RSLC_INTERP_FLAT || t->base != RSLC_BASE_FLOAT)
         air_ns(e, &m, "air.flat");
      else if (v->interp == RSLC_INTERP_NOPERSPECTIVE)
      {
         air_ns(e, &m, "air.center");
         air_ns(e, &m, "air.no_perspective");
      }
      else
      {
         air_ns(e, &m, (v->quals & RSLC_VQ_SAMPLE) ? "air.sample"
               : (v->quals & RSLC_VQ_CENTROID) ? "air.centroid" : "air.center");
         air_ns(e, &m, "air.perspective");
      }
   }
   air_named(e, &m, air_msl_name(e, t), name);
   air_io_end(e, io, &m);
   (*loc)++;
}

/* Its value, from the parameters from *@arg on */
static uint32_t air_input_value(struct air_emit *e, const struct rslc_type *t, uint32_t *arg)
{
   uint32_t i, r;
   if (air_flat(t))
      return (*arg)++ | AIR_R_ARG;
   r = air_undef(e, air_rtype(e, t, true));
   for (i = 0; i < air_parts(t) && e->ok; i++)
      r = air_set(e, t, r, i, air_input_value(e, air_part(e, t, i), arg));
   return r;
}

static void air_output(struct air_emit *e, struct air_io *io, const struct rslc_var *v,
      const struct rslc_type *t, uint32_t val, uint32_t *loc)
{
   struct air_node m;
   uint32_t i;
   bool vertex = e->c->stage == RSLC_STAGE_VERTEX;
   if (!air_flat(t))
   {
      for (i = 0; i < air_parts(t) && e->ok; i++)
         air_output(e, io, v, air_part(e, t, i), air_get(e, t, val, i), loc);
      return;
   }
#ifdef RSLC_EXTENDED
   if (t->base == RSLC_BASE_BOOL)
#else
   if (t->base == RSLC_BASE_BOOL || v->index)
#endif
   {
      air_fail(e, "air: no form of this output: ", v->name ? v->name->str : NULL, v->line);
      return;
   }
   m.n = 0;
   if (v->storage == RSLC_ST_BUILTIN && v->builtin == RSLC_BI_FRAGDEPTH)
   {
      air_ns(e, &m, "air.depth");
      air_ns(e, &m, "air.depth_qualifier");
      air_ns(e, &m, e->c->prog.depth_mode == RSLC_DEPTH_ANY ? "air.any"
            : e->c->prog.depth_mode == RSLC_DEPTH_GREATER ? "air.greater" : "air.less");
   }
#ifdef RSLC_EXTENDED
   else if (v->storage == RSLC_ST_BUILTIN && v->builtin == RSLC_BI_LAYER)
      air_ns(e, &m, "air.render_target_array_index");
#endif
   else if (v->storage == RSLC_ST_BUILTIN)
      air_ns(e, &m, v->builtin == RSLC_BI_POSITION ? "air.position" : "air.point_size");
   else if (vertex)
   {
      air_ns(e, &m, "air.vertex_output");
      air_ns(e, &m, air_locn(e, *loc));
   }
   else
   {
      air_ns(e, &m, "air.render_target");
      air_ni(e, &m, *loc);
      air_ni(e, &m, v->index);
   }
   air_named(e, &m, v->storage == RSLC_ST_BUILTIN && t->base == RSLC_BASE_INT ? "uint"
         : air_msl_name(e, t), v->name && (vertex || v->storage == RSLC_ST_BUILTIN)
         ? v->name->str : NULL);
   if (io->n < AIR_MAX_ARGS)
   {
      io->types[io->n] = air_tyof(e, val);
      io->vals[io->n]  = val;
   }
   air_io_end(e, io, &m);
   (*loc)++;
}

#ifdef RSLC_EXTENDED
/* gl_ClipDistance: an array, one result */
static void air_clip_output(struct air_emit *e, struct air_io *io, const struct rslc_var *v,
      uint32_t val)
{
   struct air_node m;
   m.n = 0;
   air_ns(e, &m, "air.clip_distance");
   air_ns(e, &m, "air.clip_distance_array_size");
   air_ni(e, &m, v->type->array_len);
   air_named(e, &m, "float", v->name->str);
   if (io->n < AIR_MAX_ARGS)
   {
      io->types[io->n] = air_tyof(e, val);
      io->vals[io->n]  = val;
   }
   air_io_end(e, io, &m);
}
#endif

/* A block: the parameter, and what its members are */
static void air_block(struct air_emit *e, struct air_io *io, unsigned idx)
{
   const struct rslc_blockdecl *b = &e->c->prog.blocks[idx];
   const char *type = b->type->name ? b->type->name->str : (b->push ? "Push" : "UBO");
   const char *name = b->instance ? b->instance->str : (b->push ? "_push" : "_ubo");
   struct air_node m;
   uint32_t al, size, st, i, words, body, slot = b->push ? 1 : 0;
   uint32_t *info;
   struct rslc_mark mark;
   bool flat = true;
   unsigned space = 2, ptr = 1;

   rslc_layout_of_type(b->type, b->std140, &al, &size, &st);
#ifdef RSLC_EXTENDED
   if (b->binding != RSLC_UNSET)
      slot = b->binding;
   if (b->buffer)
   {
      /* one that ends in an array of any length: one element of it */
      const struct rslc_type *last = b->type->nfields
         ? b->type->fields[b->type->nfields - 1].type : NULL;
      if (last && last->kind == RSLC_TY_ARRAY && !last->array_len)
      {
         uint32_t la, ls, lst;
         rslc_layout_of_type(last, b->std140, &la, &ls, &lst);
         size = rslc_layout_field_offset(b->type, b->type->nfields - 1, b->std140) + lst;
      }
      flat  = false;
      space = 1;
      ptr   = b->readonly ? 1 : 2;
   }
#endif
   words = air_type(e, AIR_T_ARRAY, size / 4, e->t_i32, NULL, NULL);
   body  = air_type(e, AIR_T_STRUCT, 1, 0, &words, air_strz(e, b->push ? "struct.Push"
            : "struct.UBO"));
   e->block_ptr[idx] = air_param(e, air_ptr(e, body, space), ptr, &m);
   air_ns(e, &m, "air.buffer");
   air_ns(e, &m, "air.buffer_size");
   air_ni(e, &m, size);
   air_ns(e, &m, "air.location_index");
   air_ni(e, &m, slot);
   air_ni(e, &m, 1);
   air_ns(e, &m, ptr == 2 ? "air.read_write" : "air.read");
   if (e->later)
   {
      air_ns(e, &m, "air.address_space");
      air_ni(e, &m, space);
   }
   /* offset, size, array length, type, name, of each member */
   rslc_scratch_mark(e->c, &mark);
   info = (uint32_t*)rslc_scratch_alloc(e->c, (5 * b->type->nfields + 1) * sizeof(*info));
   if (!info)
   {
      e->ok = false;
      return;
   }
   for (i = 0; i < b->type->nfields && flat; i++)
   {
      const struct rslc_type *t = b->type->fields[i].type;
      uint32_t fs, len = t->kind == RSLC_TY_ARRAY ? t->array_len : 0;
      if (len)
         t = t->elem;
      if (!air_flat(t) && t->kind != RSLC_TY_MAT)
      {
         flat = false;
         break;
      }
      rslc_layout_of_type(t, b->std140, &al, &fs, &st);
      info[5 * i]     = air_mdi(e, rslc_layout_field_offset(b->type, i, b->std140));
      info[5 * i + 1] = air_mdi(e, fs);
      info[5 * i + 2] = air_mdi(e, len);
      info[5 * i + 3] = air_mds(e, air_msl_name(e, t));
      info[5 * i + 4] = air_mds(e, b->type->fields[i].name->str);
   }
   if (flat)
   {
      uint32_t id = air_mdn(e, info, 5 * b->type->nfields);
      air_ns(e, &m, "air.struct_type_info");
      air_nadd(e, &m, id);
   }
   rslc_scratch_release(e->c, &mark);
   air_ns(e, &m, "air.arg_type_size");
   air_ni(e, &m, size);
   air_ns(e, &m, "air.arg_type_align_size");
   air_ni(e, &m, 16);
   air_named(e, &m, type, name);
   air_io_end(e, io, &m);
}

/* A texture's parameter: of a sampler or an image of type @t at @binding */
static uint32_t air_tex_param(struct air_emit *e, struct air_io *io, const struct rslc_type *t,
      const char *name, uint32_t binding, uint32_t line)
{
   static const char *const base[3] = { "<float, ", "<int, ", "<uint, " };
   const char *kind = air_tex_kind(t);
   const char *how  = "sample";
   struct air_node m;
   char     buf[48];
   uint32_t ref, opaque;
   unsigned ptr = 1;
   if (!kind)
      return air_fail(e, "air: no form of this sampler: ", name, line);
#ifdef RSLC_EXTENDED
   if (RSLC_TY_IS_IMAGE(t->kind))
   {
      how = t->rows == RSLC_IMG_WRITEONLY ? "write" : t->rows == RSLC_IMG_READONLY ? "read"
         : "read_write";
      ptr = t->rows == RSLC_IMG_READONLY ? 1 : 2;
   }
   else if (t->kind == RSLC_TY_SAMPLER2DMSARRAY || t->kind == RSLC_TY_SAMPLERBUFFER)
      how = "read";
#endif
   strcpy(buf, "struct._");
   strcat(buf, kind);
   strcat(buf, "_t");
   opaque = air_type(e, AIR_T_OPAQUE, 0, 0, NULL, air_strz(e, buf));
   ref    = air_param(e, air_ptr(e, opaque, 1), ptr, &m);
   air_ns(e, &m, "air.texture");
   air_ns(e, &m, "air.location_index");
   air_ni(e, &m, binding);
   air_ni(e, &m, 1);
   strcpy(buf, "air.");
   strcat(buf, how);
   air_ns(e, &m, buf);
   /* texture_2d_array is texture2d_array<float, sample> */
   strcpy(buf, "texture");
   strcat(buf, kind[8] == '2' ? "2d" : "_buffer");
   if (kind[8] == '2')
      strcat(buf, kind + 10);
   strcat(buf, base[t->base == RSLC_BASE_INT ? 1 : t->base == RSLC_BASE_UINT ? 2 : 0]);
   strcat(buf, how);
   strcat(buf, ">");
   air_named(e, &m, air_strz(e, buf), name);
   air_io_end(e, io, &m);
   return ref;
}

static void air_sampler(struct air_emit *e, struct air_io *io, const struct rslc_var *v)
{
   struct air_node m;
   const struct rslc_type *t = v->type;
   uint32_t binding = v->binding == RSLC_UNSET ? 0 : v->binding;
   uint32_t opaque, ref, i, n = 1;
   bool     sampled = true;
   const char *name = v->name ? v->name->str : "tex";
#ifdef RSLC_EXTENDED
   if (t->kind == RSLC_TY_ARRAY)
   {
      n = t->array_len;
      t = t->elem;
   }
   sampled = t->kind != RSLC_TY_SAMPLERBUFFER && t->kind != RSLC_TY_SAMPLER2DMSARRAY;
   if (n != 1 && !sampled)
   {
      air_fail(e, "air: no form of this sampler: ", name, v->line);
      return;
   }
#endif
   for (i = 0; i < n && e->ok; i++)
   {
      ref = air_tex_param(e, io, t, name, binding + i, v->line);
      if (!i)
      {
         e->vars[v->id].kind = AIR_V_SAMPLER;
         e->vars[v->id].ref  = ref;
      }
      if (!sampled || !e->ok)
         continue;
      opaque = air_type(e, AIR_T_OPAQUE, 0, 0, NULL, air_strz(e, "struct._sampler_t"));
      air_param(e, air_ptr(e, opaque, 2), 1, &m);
      air_ns(e, &m, "air.sampler");
      air_ns(e, &m, "air.location_index");
      air_ni(e, &m, binding + i);
      air_ni(e, &m, 1);
      air_named(e, &m, "sampler", name);
      air_io_end(e, io, &m);
   }
}

#ifdef RSLC_EXTENDED
/* A storage image, and an input attachment: what the colour attachment has */
static void air_image(struct air_emit *e, struct air_io *io, const struct rslc_var *v)
{
   struct air_node m;
   const char *name = v->name ? v->name->str : "image";
   if (v->storage == RSLC_ST_IMAGE)
   {
      e->vars[v->id].ref  = air_tex_param(e, io, v->type, name,
            v->binding == RSLC_UNSET ? 0 : v->binding, v->line);
      e->vars[v->id].kind = AIR_V_SAMPLER;
      return;
   }
   if (v->type->base != RSLC_BASE_FLOAT)
   {
      air_fail(e, "air: no form of this input attachment: ", name, v->line);
      return;
   }
   if (!e->later)
   {
      air_fail(e, "air: an input attachment is Metal 2.3's: ", name, v->line);
      return;
   }
   e->fetches          = true;
   e->vars[v->id].kind = AIR_V_VALUE;
   e->vars[v->id].ref  = air_param(e, air_vec(e, e->t_float, 4), 0, &m);
   air_ns(e, &m, "air.render_target");
   air_ni(e, &m, v->member);
   air_ni(e, &m, 0);
   air_named(e, &m, "float4", name);
   air_io_end(e, io, &m);
}
#endif

/* What the stage is given and writes that is no variable of its own */

/* A builtin variable that is a result */
static bool air_written(const struct air_emit *e, const struct rslc_var *v)
{
   if (v->storage != RSLC_ST_BUILTIN)
      return false;
   if (e->c->stage == RSLC_STAGE_FRAGMENT)
      return v->builtin == RSLC_BI_FRAGDEPTH;
#ifdef RSLC_EXTENDED
   if (v->builtin == RSLC_BI_LAYER)
      return v->dir == RSLC_DIR_OUT;
#endif
   return e->c->stage == RSLC_STAGE_VERTEX && (v->builtin == RSLC_BI_POSITION
         || v->builtin == RSLC_BI_POINTSIZE || v->builtin == RSLC_BI_CLIPDISTANCE);
}

static void air_builtin_params(struct air_emit *e, struct air_io *io)
{
   const struct rslc_prog *pr = &e->c->prog;
   struct air_node m;
   uint32_t i;
   for (i = 1; i < pr->nvars && e->ok; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!v->global || v->storage != RSLC_ST_BUILTIN || !e->used[i])
         continue;
      switch (v->builtin)
      {
         case RSLC_BI_FRAGCOORD:
            e->vars[i].ref = air_param(e, air_vec(e, e->t_float, 4), 0, &m);
            air_ns(e, &m, "air.position");
            air_ns(e, &m, "air.center");
            air_ns(e, &m, "air.no_perspective");
            air_named(e, &m, "float4", "gl_FragCoord");
            break;
         case RSLC_BI_VERTEXINDEX:
         case RSLC_BI_INSTANCEINDEX:
            e->vars[i].ref = air_param(e, e->t_i32, 0, &m);
            air_ns(e, &m, v->builtin == RSLC_BI_VERTEXINDEX ? "air.vertex_id" : "air.instance_id");
            air_named(e, &m, "uint", v->name->str);
            break;
         case RSLC_BI_FRONTFACING:
            e->vars[i].ref = air_param(e, e->t_i1, 0, &m);
            air_ns(e, &m, "air.front_facing");
            air_named(e, &m, "bool", v->name->str);
            break;
#ifdef RSLC_EXTENDED
         case RSLC_BI_LAYER:
            if (air_written(e, v))
               continue;
            /* fall through */
         case RSLC_BI_SAMPLEID:
         case RSLC_BI_LOCALINVOCATIONINDEX:
            e->vars[i].ref = air_param(e, e->t_i32, 0, &m);
            air_ns(e, &m, v->builtin == RSLC_BI_SAMPLEID ? "air.sample_id"
                  : v->builtin == RSLC_BI_LAYER ? "air.render_target_array_index"
                  : "air.thread_index_in_threadgroup");
            air_named(e, &m, "uint", v->name->str);
            break;
         case RSLC_BI_GLOBALINVOCATIONID:
         case RSLC_BI_LOCALINVOCATIONID:
         case RSLC_BI_WORKGROUPID:
         case RSLC_BI_NUMWORKGROUPS:
            e->vars[i].ref = air_param(e, air_vec(e, e->t_i32, 3), 0, &m);
            air_ns(e, &m, v->builtin == RSLC_BI_GLOBALINVOCATIONID ? "air.thread_position_in_grid"
                  : v->builtin == RSLC_BI_LOCALINVOCATIONID ? "air.thread_position_in_threadgroup"
                  : v->builtin == RSLC_BI_WORKGROUPID ? "air.threadgroup_position_in_grid"
                  : "air.threadgroups_per_grid");
            air_named(e, &m, "uint3", v->name->str);
            break;
         case RSLC_BI_HELPERINVOCATION:
            continue;   /* a function's */
         case RSLC_BI_CLIPDISTANCE:
#endif
         case RSLC_BI_FRAGDEPTH:
         case RSLC_BI_POSITION:
         case RSLC_BI_POINTSIZE:
            if (air_written(e, v))
               continue;
            /* fall through */
         default:
            air_fail(e, "air: no form of ", v->name->str, v->line);
            continue;
      }
      e->vars[i].kind = AIR_V_VALUE;
      air_io_end(e, io, &m);
   }
}

/* What the module says it is */
static void air_module_md(struct air_emit *e, const uint32_t *sdk)
{
   static const char *const how[3] = { "air.compile.denorms_disable",
      "air.compile.fast_math_enable", "air.compile.framebuffer_fetch_disable" };
   struct air_node m;
   uint32_t ids[3], k[2], t, i;

   m.n  = 0;
   k[0] = air_ci(e, sdk[0]);
   k[1] = air_ci(e, sdk[1]);
   t    = air_type(e, AIR_T_ARRAY, 2, e->t_i32, NULL, NULL);
   air_ni(e, &m, 2);
   air_ns(e, &m, "SDK Version");
   air_nadd(e, &m, air_mdv(e, t, air_cagg(e, t, k, 2)));
   ids[0] = air_nend(e, &m);
   air_ni(e, &m, 1);
   air_ns(e, &m, "wchar_size");
   air_ni(e, &m, 4);
   ids[1] = air_nend(e, &m);
   air_mdnamed(e, "llvm.module.flags", ids, 2);
   air_ns(e, &m, "rslc");
   ids[0] = air_nend(e, &m);
   air_mdnamed(e, "llvm.ident", ids, 1);
   for (i = 0; i < 3; i++)
      air_ni(e, &m, !i ? 2 : i == 1 && e->later ? 3 : 0);
   ids[0] = air_nend(e, &m);
   air_mdnamed(e, "air.version", ids, 1);
   air_ns(e, &m, "Metal");
   for (i = 0; i < 3; i++)
      air_ni(e, &m, !i ? 2 : i == 1 && e->later ? 3 : 0);
   ids[0] = air_nend(e, &m);
   air_mdnamed(e, "air.language_version", ids, 1);
   for (i = 0; i < 3; i++)
   {
      air_ns(e, &m, i == 2 && e->fetches ? "air.compile.framebuffer_fetch_enable" : how[i]);
      ids[i] = air_nend(e, &m);
   }
   air_mdnamed(e, "air.compile_options", ids, 3);
}

/* Whether an input, a block or a sampler is a parameter.  An emulator's
 * stage has only those it reads, as its MSL has: Metal wants a vertex
 * descriptor to have every attribute that is declared. */
static bool air_declared(const struct air_emit *e, const struct rslc_var *v)
{
#ifdef RSLC_EXTENDED
   if (v->storage == RSLC_ST_IN || v->binding != RSLC_UNSET)
      return e->used[v->id] != 0;
#else
   (void)e;
   (void)v;
#endif
   return true;
}

static bool air_block_declared(const struct air_emit *e, unsigned block)
{
   if (!e->c->prog.has_block[block])
      return false;
#ifdef RSLC_EXTENDED
   if (e->c->prog.blocks[block].binding != RSLC_UNSET)
      return e->block_used[block] != 0;
#endif
   return true;
}

/* The entry point: every input, block and sampler the stage declares, in
 * the printer's order, main(), and what it wrote */
static void air_stage(struct air_emit *e, const uint32_t *sdk)
{
   const struct rslc_prog *pr = &e->c->prog;
   struct air_io *in, *out;
   struct air_fn *f;
   struct air_lv  lv;
   uint32_t i, loc, entry, ret, fnty, ids[4], outs, ins;
   uint32_t types[AIR_MAX_ARGS];
   bool fragment = e->c->stage == RSLC_STAGE_FRAGMENT;

   in  = (struct air_io*)rslc_arena_zalloc(e->c, sizeof(*in));
   out = (struct air_io*)rslc_arena_zalloc(e->c, sizeof(*out));
   if (!in || !out)
   {
      e->ok = false;
      return;
   }
   /* the first function; its type is what the rest comes to */
   air_fn(e, air_strz(e, "main0"), 0, 0, AIR_A_MAIN);

   for (i = 0; i < pr->ninputs && e->ok; i++)
   {
      const struct rslc_var *v = pr->inputs[i];
      if (!air_declared(e, v))
         continue;
      loc = v->location == RSLC_UNSET ? 0 : v->location;
      air_input(e, in, v, v->type, &loc);
   }
   for (i = 0; i < RSLC_MAX_BLOCKS && e->ok; i++)
      if (air_block_declared(e, i))
         air_block(e, in, i);
   for (i = 0; i < pr->nsamplers && e->ok; i++)
      if (air_declared(e, pr->samplers[i]))
         air_sampler(e, in, pr->samplers[i]);
#ifdef RSLC_EXTENDED
   for (i = 1; i < pr->nvars && e->ok; i++)
      if ((pr->vars[i]->storage == RSLC_ST_IMAGE || pr->vars[i]->storage == RSLC_ST_SUBPASS)
            && e->used[i])
         air_image(e, in, pr->vars[i]);
#endif
   air_builtin_params(e, in);
   ins   = air_mdn(e, in->nodes, in->n);
   entry = air_label(e);
   if (!e->ok)
      return;

   /* the first block, which nothing branches to: the inputs put together,
    * each block's bytes, and what starts as something */
   AIR_AT(e->labels, struct air_label, entry - 1)->refs = 1;
   air_place(e, entry);
   for (i = 0, loc = 1; i < pr->ninputs && e->ok; i++)
   {
      const struct rslc_var *v = pr->inputs[i];
      if (!air_declared(e, v))
         continue;
      e->vars[v->id].kind = AIR_V_VALUE;
      e->vars[v->id].ref  = air_input_value(e, v->type, &loc);
   }
   for (i = 0; i < RSLC_MAX_BLOCKS && e->ok; i++)
      if (air_block_declared(e, i))
         e->block_ptr[i] = air_cast(e, AIR_BITCAST, e->block_ptr[i], air_ptr(e, e->t_i8,
                  air_ty(e, air_tyof(e, e->block_ptr[i]))->a));
   for (i = 1; i < pr->nvars && e->ok; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!v->global)
         continue;
      if (v->storage == RSLC_ST_OUT || (e->used[i] && air_written(e, v)))
      {
         e->vars[i].kind = AIR_V_SLOT;
         e->vars[i].ref  = air_slot(e, air_rtype(e, v->type, true));
      }
      else if ((v->storage != RSLC_ST_GLOBAL && v->storage != RSLC_ST_CONST) || !e->used[i]
            || air_var(e, v)->kind != AIR_V_SLOT)
         continue;
      if (v->init)
      {
         loc = air_rvalue(e, v->init);
         air_lv_var(e, v, &lv);
         air_write(e, &lv, loc);
      }
      else
         air_store(e, e->vars[i].ref, air_null(e, air_rtype(e, v->type, true)), 4);
   }
   e->ret_label = air_label(e);
   if (e->ok)
      air_stmt(e, pr->main_fn->body);
   air_place(e, e->ret_label);
   if (!e->cur)
      air_fail(e, "air: a stage that does not end", NULL, 0);
   if (!e->ok)
      return;

   for (i = 0; i < pr->noutputs && e->ok; i++)
   {
      const struct rslc_var *v = pr->outputs[i];
      air_lv_var(e, v, &lv);
      loc = v->location == RSLC_UNSET ? 0 : v->location;
      air_output(e, out, v, v->type, air_read(e, &lv), &loc);
   }
   for (i = 1; i < pr->nvars && e->ok; i++)
   {
      const struct rslc_var *v = pr->vars[i];
      if (!v->global || v->storage != RSLC_ST_BUILTIN || e->vars[i].kind != AIR_V_SLOT)
         continue;
      loc = 0;
      air_lv_var(e, v, &lv);
#ifdef RSLC_EXTENDED
      if (v->builtin == RSLC_BI_CLIPDISTANCE)
      {
         air_clip_output(e, out, v, air_read(e, &lv));
         continue;
      }
#endif
      air_output(e, out, v, v->type, air_read(e, &lv), &loc);
   }
   outs = air_mdn(e, out->nodes, out->n);
   ret  = !out->n ? e->t_void : fragment && out->n == 1 ? out->types[0]
      : air_type(e, AIR_T_STRUCT, out->n, 1, out->types, NULL);
   if (out->n)
   {
      uint32_t v = out->vals[0];
      if (!fragment || out->n > 1)
      {
         v = air_undef(e, ret);
         for (i = 0; i < out->n; i++)
         {
            uint32_t o[3];
            o[0] = v;
            o[1] = out->vals[i];
            o[2] = i;
            v    = air_inst(e, AIR_I_INV, 0, ret, o, 3);
         }
      }
      air_inst(e, AIR_I_RET, 0, e->t_void, &v, 1);
   }
   else
      air_inst(e, AIR_I_RET, 0, e->t_void, NULL, 0);

   for (i = 0; i < e->nargs; i++)
      types[i] = e->args[i].type;
   fnty = air_type(e, AIR_T_FUNC, e->nargs, ret, types, NULL);
   i    = air_ptr(e, fnty, 0);
   if (!e->ok)
      return;
   f       = AIR_AT(e->fns, struct air_fn, 0);
   f->type = fnty;
   f->ret  = ret;
   air_module_md(e, sdk);
   ids[0] = air_mdv(e, i, 1 | AIR_R_FN);
   ids[1] = outs;
   ids[2] = ins;
   i      = 3;
#ifdef RSLC_EXTENDED
   if (fragment && pr->early_fragment_tests)
      ids[i++] = air_mds(e, "early_fragment_tests");
   if (e->c->stage == RSLC_STAGE_COMPUTE)
   {
      ids[0] = air_mdn(e, ids, i);
      air_mdnamed(e, "air.kernel", ids, 1);
      return;
   }
#endif
   ids[0] = air_mdn(e, ids, i);
   air_mdnamed(e, fragment ? "air.fragment" : "air.vertex", ids, 1);
}

/* ------------------------------------------------------------------ */
/* The .metallib                                                       */
/* ------------------------------------------------------------------ */

static void air_le(struct air_emit *e, struct rslc_pbuf *pb, uint32_t v, unsigned bytes)
{
   uint8_t  b[8];
   unsigned i;
   for (i = 0; i < 8; i++)
      b[i] = i < 4 ? (uint8_t)(v >> (8 * i)) : 0;
   air_put(e, pb, b, bytes);
}

static void air_tag(struct air_emit *e, struct rslc_pbuf *pb, const char *tag, uint32_t len)
{
   air_put(e, pb, tag, 4);
   air_le(e, pb, len, 2);
}

/* One function's library: a header, the list of functions, what is public
 * and what is private of each, the bitcode at a multiple of 16 */
static void air_container(struct air_emit *e, struct rslc_pbuf *pb, uint32_t platform)
{
   struct sha256_state sha;
   uint8_t  digest[32];
   uint32_t i, names = 0, pub = 4, priv = 8, code = (uint32_t)e->out.len;
   /* its own length; NAME, TYPE, HASH, MDSZ, OFFT, VERS, ENDT */
   uint32_t entry = 4 + (6 + 6) + (6 + 1) + (6 + 32) + (6 + 8) + (6 + 24) + (6 + 8) + 4;
   uint32_t at    = 88 + 4 + entry;

   for (i = 0; i < e->nattrs; i++)
      names += (uint32_t)strlen(e->attrs[i].name) + 1 + 2;
   if (e->nattrs)
      pub += (6 + 2 + names) + (6 + 2 + e->nattrs);
   while ((at + 4 + pub + priv) & 15)
      priv++;

   air_put(e, pb, "MTLB", 4);
   air_le(e, pb, platform, 2);
   air_le(e, pb, 2, 2);
   air_le(e, pb, 2, 2);
   air_le(e, pb, 0, 6);
   air_le(e, pb, at + 4 + pub + priv + code, 8);
   air_le(e, pb, 88, 8);
   air_le(e, pb, entry, 8);
   air_le(e, pb, at, 8);
   air_le(e, pb, 4 + pub, 8);
   air_le(e, pb, at + 4 + pub, 8);
   air_le(e, pb, priv, 8);
   air_le(e, pb, at + 4 + pub + priv, 8);
   air_le(e, pb, code, 8);

   air_le(e, pb, 1, 4);
   air_le(e, pb, entry, 4);
   air_tag(e, pb, "NAME", 6);
   air_put(e, pb, "main0", 6);
   air_tag(e, pb, "TYPE", 1);
   air_le(e, pb, e->c->stage == RSLC_STAGE_FRAGMENT ? 1 : e->c->stage == RSLC_STAGE_COMPUTE ? 2
         : 0, 1);
   sha256_stream_init(&sha, 0);
   sha256_stream_update(&sha, e->out.data, code);
   sha256_stream_final(&sha, digest);
   air_tag(e, pb, "HASH", 32);
   air_put(e, pb, digest, 32);
   air_tag(e, pb, "MDSZ", 8);
   air_le(e, pb, code, 8);
   air_tag(e, pb, "OFFT", 24);
   for (i = 0; i < 3; i++)
      air_le(e, pb, 0, 8);
   air_tag(e, pb, "VERS", 8);   /* AIR's, and the language's */
   for (i = 0; i < 4; i++)
      air_le(e, pb, !(i & 1) ? 2 : e->later ? 3 : 0, 2);
   air_put(e, pb, "ENDT", 4);

   air_le(e, pb, pub, 4);
   if (e->nattrs)
   {
      air_tag(e, pb, "VATT", 2 + names);
      air_le(e, pb, e->nattrs, 2);
      for (i = 0; i < e->nattrs; i++)
      {
         air_put(e, pb, e->attrs[i].name, strlen(e->attrs[i].name) + 1);
         air_le(e, pb, e->attrs[i].loc | 0x8000u, 2);
      }
      air_tag(e, pb, "VATY", 2 + e->nattrs);
      air_le(e, pb, e->nattrs, 2);
      for (i = 0; i < e->nattrs; i++)
         air_le(e, pb, e->attrs[i].kind, 1);
   }
   air_put(e, pb, "ENDT", 4);
   air_le(e, pb, 4, 4);
   air_put(e, pb, "ENDT", 4);
   for (i = 8; i < priv; i++)
      air_le(e, pb, 0, 1);
   air_put(e, pb, e->out.data, code);
}

bool rslc_emit_air(struct rslc_ctx *c, struct rslc_result *result)
{
   static const struct { const char *triple; uint32_t sdk[2]; uint32_t platform; } os[4] =
   {
      { "air64-apple-macosx10.13.0", { 11, 1 }, 0x8001 },
      { "air64-apple-ios11.0.0",     { 14, 2 }, 0x0001 },
      { "air64-apple-macosx11.0.0",  { 11, 1 }, 0x8001 },
      { "air64-apple-ios14.0.0",     { 14, 2 }, 0x0001 }
   };
   const struct rslc_prog *pr = &c->prog;
   struct air_emit *e = (struct air_emit*)rslc_arena_zalloc(c, sizeof(*e));
   struct rslc_pbuf  blob;
   struct rslc_pbuf *all[12];
   uint8_t *reach;
   unsigned i, target = c->opts->version <= RSLC_AIR_IOS_14 ? c->opts->version : 0;
   bool ok;

   if (!e)
      return false;
   if (!pr->main_fn)
   {
      rslc_err(c, "no main() in stage", NULL, 0);
      return false;
   }
#ifdef RSLC_EXTENDED
   if (c->stage == RSLC_STAGE_GEOMETRY)
   {
      rslc_err(c, "air: no geometry stage", NULL, 0);
      return false;
   }
#else
   if (c->stage != RSLC_STAGE_VERTEX && c->stage != RSLC_STAGE_FRAGMENT)
   {
      rslc_err(c, "air: vertex and fragment stages only", NULL, 0);
      return false;
   }
#endif
   e->c     = c;
   e->later = target >= RSLC_AIR_MACOS_11;
   reach   = (uint8_t*)rslc_arena_zalloc(c, pr->nfuncs + 1);
   e->used = (uint8_t*)rslc_arena_zalloc(c, pr->nvars + 1);
   e->vars = (struct air_var*)rslc_arena_zalloc(c, (pr->nvars + 1) * sizeof(*e->vars));
   ok      = reach && e->used && e->vars;
   for (i = 0; ok && i < RSLC_MAX_BLOCKS; i++)
      if (pr->has_block[i])
      {
         e->active[i] = (uint8_t*)rslc_arena_zalloc(c, pr->blocks[i].type->nfields + 1);
         ok           = e->active[i] != NULL;
      }
   if (!ok)
      return false;
   all[0] = &e->types;   all[1]  = &e->type_ops; all[2]  = &e->consts; all[3]  = &e->const_ops;
   all[4] = &e->fns;     all[5]  = &e->globals;  all[6]  = &e->slots;  all[7]  = &e->vtypes;
   all[8] = &e->labels;  all[9]  = &e->md;       all[10] = &e->code;   all[11] = &e->out;
   for (i = 0; ok && i < 12; i++)
      ok = rslc_pbuf_init(c, all[i], 0, i < 7 ? 2048 : i < 10 ? 8192 : 32768);
   e->ok = ok;

   rslc_reach_funcs(c, reach);
   for (i = 1; i < pr->nfuncs; i++)
      if (reach[i] && pr->funcs[i]->body)
         air_mark(e, pr->funcs[i]->body);
   for (i = 1; i < pr->nvars; i++)
      if (pr->vars[i]->global && pr->vars[i]->init)
         air_mark(e, pr->vars[i]->init);

   if (e->ok)
   {
      e->t_void  = air_type(e, AIR_T_VOID, 0, 0, NULL, NULL);
      e->t_float = air_type(e, AIR_T_FLOAT, 0, 0, NULL, NULL);
      e->t_half  = air_type(e, AIR_T_HALF, 0, 0, NULL, NULL);
      e->t_i1    = air_type(e, AIR_T_INT, 1, 0, NULL, NULL);
      e->t_i8    = air_type(e, AIR_T_INT, 8, 0, NULL, NULL);
      e->t_i32   = air_type(e, AIR_T_INT, 32, 0, NULL, NULL);
      e->t_meta  = air_type(e, AIR_T_META, 0, 0, NULL, NULL);
      e->t_bytes = air_ptr(e, e->t_i8, 2);
   }
   if (e->ok)
      air_stage(e, os[target].sdk);
   if (e->ok)
      air_write_module(e, os[target].triple);
   ok = false;
   if (e->ok && rslc_blob_begin(c, &blob, e->out.len + 1024, e->active, e->used))
   {
      air_container(e, &blob, os[target].platform);
      ok = e->ok;
      if (!ok)
         rslc_pbuf_free(c, &blob);
   }
   for (i = 0; i < 12; i++)
      rslc_pbuf_free(c, all[i]);
   if (!ok)
   {
      if (!c->failed)
         rslc_err(c, "air: out of memory", NULL, 0);
      return false;
   }
   rslc_blob_end(c, &blob, RSLC_DST_AIR, result);
   {
      const struct rslc_blob_hdr *h = (const struct rslc_blob_hdr*)result->blob;
      result->spirv     = (const uint32_t*)((const uint8_t*)result->blob + h->payload_off);
      result->spirv_len = h->payload_len / 4;
   }
   return true;
}

#endif /* RSLC_AIR */
