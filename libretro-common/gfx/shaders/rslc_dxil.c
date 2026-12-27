/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rslc_dxil.c).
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

/* rslc TU 5 (RSLC_EXTENDED): Direct3D 12's shader format, DXIL.
 *
 * A DXIL container is made from the Direct3D bytecode container
 * rslc_dxbc.c makes of the same stage, so the two are one stage to the
 * letter: the same registers, the same signatures, the same arithmetic.
 * The tokenized program is read back an instruction at a time and
 * written as the LLVM 3.7 bitcode of a module of DXIL 1.0 (shader model
 * 6.0), which every Direct3D 12 driver takes:
 *
 *  - a component of a temporary register is a stack slot (an alloca)
 *    of a float or of an i32, whichever the program uses it as more
 *    often; a value read as the other is cast bit for bit.  Within a
 *    basic block a slot's value is remembered, so the slot is read
 *    only where control flow joins.  The driver's compiler makes
 *    values of the slots again; no phi is written here.
 *  - an indexable temporary is an array on the stack.
 *  - inputs, outputs, constant buffers, textures and samplers are
 *    the dx.op calls of the same name, element for element and
 *    register for register as the bytecode declares them; a resource
 *    is in register space 0.
 *  - if, loop, switch and their breaks are basic blocks and branches.
 *
 * The container has the program (DXIL), the two signatures (ISG1,
 * OSG1), the feature flags (SFI0) and what a pipeline is checked
 * against (PSV0), under the same checksum the bytecode container has.
 *
 * An unsigned division and a product's two words are the dx.op calls
 * that divide by zero as the bytecode does, which LLVM's own division
 * leaves undefined.
 *
 * Vertex and fragment stages, as far as this goes. */

#include <string.h>

#include "rslc_share.h"

#if defined(RSLC_EXTENDED) && !defined(RSLC_NO_DXBC)

/* DXIL's data layout.  A test that reads the bitcode with a newer LLVM,
 * which refuses this one, builds with another. */
#ifndef RSLC_DXIL_DATALAYOUT
#define RSLC_DXIL_DATALAYOUT \
   "e-m:e-p:32:32-i1:32-i8:32-i16:32-i32:32-i64:64-f16:32-f32:32-f64:64-n8:16:32:64"
#endif

/* ------------------------------------------------------------------ */
/* The module being built                                              */
/* ------------------------------------------------------------------ */

enum dl_type_kind
{
   DL_T_VOID = 0, DL_T_FLOAT, DL_T_INT, DL_T_PTR, DL_T_ARRAY, DL_T_STRUCT, DL_T_FUNC
};

struct dl_type
{
   uint8_t     kind;
   uint32_t    a;       /* an int's width, an array's count, a struct's or function's operand count */
   uint32_t    b;       /* a pointer's or array's element, a function's result */
   uint32_t    ops;     /* a struct's members, a function's parameters: where in type_ops */
   const char *name;    /* a named struct's */
};

enum dl_const_kind { DL_C_INT = 0, DL_C_FLOAT, DL_C_UNDEF, DL_C_NULL };

struct dl_const
{
   int64_t  v;
   uint32_t type;
   uint32_t kind;
   uint32_t next;   /* the one before it on its chain of const_heads, + 1 */
};

struct dl_fn
{
   const char *name;
   uint32_t    type;
   uint8_t     decl;
   uint8_t     attr;   /* 1 nounwind, 2 and readnone, 3 and readonly,
                          4 nounwind and noduplicate */
};

/* A global: workgroup memory, an array of words in address space 3 */
struct dl_global
{
   uint32_t type;      /* what it holds */
   uint32_t init;      /* its undefined value, a constant */
};

/* A value: an instruction's result by its number among the results, a
 * constant or a function by its place in its table. */
#define DL_CONST_REF 0x40000000u
#define DL_FN_REF    0x80000000u
#define DL_GLOBAL_REF 0xC0000000u
#define DL_REF_MASK  0x3FFFFFFFu
#define DL_NONE      0xFFFFFFFFu

enum dl_inst_op
{
   DL_I_BINOP = 0, DL_I_CAST, DL_I_CMP, DL_I_SELECT, DL_I_CALL, DL_I_ALLOCA, DL_I_LOAD,
   DL_I_STORE, DL_I_GEP, DL_I_EXTRACT, DL_I_BR, DL_I_CONDBR, DL_I_SWITCH, DL_I_RET,
   DL_I_LABEL, DL_I_ATOMICRMW, DL_I_CMPXCHG
};

struct dl_inst
{
   uint8_t  op;
   uint8_t  sub;    /* the binary operation, the cast, the predicate, the call's attributes */
   uint16_t n;      /* operands */
   uint32_t type;
   uint32_t ops;    /* where in the operands */
};

/* LLVM's numbers */
enum
{
   DL_ADD = 0, DL_SUB = 1, DL_MUL = 2, DL_UDIV = 3, DL_SDIV = 4, DL_UREM = 5, DL_SREM = 6,
   DL_SHL = 7, DL_LSHR = 8, DL_ASHR = 9, DL_AND = 10, DL_OR = 11, DL_XOR = 12
};
enum
{
   DL_TRUNC = 0, DL_ZEXT = 1, DL_SEXT = 2, DL_FPTOUI = 3, DL_FPTOSI = 4, DL_UITOFP = 5,
   DL_SITOFP = 6
};
enum
{
   DL_FCMP_OEQ = 1, DL_FCMP_OGE = 3, DL_FCMP_OLT = 4, DL_FCMP_UNE = 14,
   DL_ICMP_EQ = 32, DL_ICMP_NE = 33, DL_ICMP_UGE = 35, DL_ICMP_ULT = 36,
   DL_ICMP_SGE = 39, DL_ICMP_SLT = 40
};

/* A metadata record as it will be written, its operands after it. */
struct dl_md
{
   uint16_t code;
   uint16_t n;
   uint32_t ops;
};

struct dl_args
{
   uint32_t t[20];
   uint32_t v[20];
   unsigned n;
};

struct dl_mod
{
   struct rslc_ctx *c;
   bool             failed;

   struct rslc_pbuf types;      /* struct dl_type */
   struct rslc_pbuf type_ops;   /* uint32_t */
   struct rslc_pbuf consts;     /* struct dl_const */
   struct rslc_pbuf fns;        /* struct dl_fn */
   struct rslc_pbuf globals;    /* struct dl_global */
   struct rslc_pbuf insts;      /* struct dl_inst */
   struct rslc_pbuf ops;        /* uint32_t */
   struct rslc_pbuf mds;        /* struct dl_md */
   struct rslc_pbuf named;      /* struct dl_md: the named ones, which are written last */
   struct rslc_pbuf md_ops;     /* uint32_t */
   struct rslc_pbuf labels;     /* uint32_t: a label's place among the blocks */
   struct rslc_pbuf out;        /* the bitstream's words */

   uint32_t *const_heads;       /* a hash of consts: the newest on each chain, + 1 */
   uint32_t nconst_heads;       /* a power of two */
   uint32_t nvalues;            /* instruction results so far */
   uint32_t nblocks;            /* blocks begun so far */
   uint32_t nmd;                /* metadata that has a number so far */
   uint32_t precise;            /* the node a call that must not be done another way
                                 * points to, or DL_NONE */
   bool     terminated;         /* the block being written has ended */
   uint32_t gen;                /* which block: what is remembered of slots is a block's */

   /* the bitstream */
   uint32_t cur;
   unsigned cur_bits;
   unsigned width;

   /* types everything uses */
   uint32_t t_void, t_float, t_i1, t_i8, t_i32, t_i64;
   uint32_t t_handle, t_resret_f, t_resret_i, t_cbret_f, t_cbret_i, t_dims, t_twoi32, t_i32c;
};

static void dl_fail(struct dl_mod *d, const char *msg)
{
   if (!d->failed)
   {
      d->failed = true;
      if (!d->c->failed)
         rslc_err(d->c, "dxil: ", msg, 0);
   }
}

static void dl_put(struct dl_mod *d, struct rslc_pbuf *pb, const void *src, size_t len)
{
   if (!d->failed && !rslc_pbuf_put(d->c, pb, src, len))
      d->failed = true;
}

#define DL_COUNT(pb, T) ((uint32_t)((pb).len / sizeof(T)))
#define DL_AT(pb, T, i) (((T*)(void*)(pb).data) + (i))

/* --- types --- */

static uint32_t dl_type(struct dl_mod *d, unsigned kind, uint32_t a, uint32_t b,
      const uint32_t *ops, const char *name)
{
   struct dl_type t;
   uint32_t i, n = DL_COUNT(d->types, struct dl_type);
   uint32_t nops = (kind == DL_T_STRUCT || kind == DL_T_FUNC) ? a : 0;

   for (i = 0; i < n; i++)
   {
      const struct dl_type *o = DL_AT(d->types, struct dl_type, i);
      if (o->kind != kind || o->a != a || o->b != b)
         continue;
      if (kind == DL_T_STRUCT && strcmp(o->name, name))
         continue;
      if (nops && memcmp(DL_AT(d->type_ops, uint32_t, o->ops), ops, nops * sizeof(uint32_t)))
         continue;
      return i;
   }
   t.kind = (uint8_t)kind;
   t.a    = a;
   t.b    = b;
   t.ops  = DL_COUNT(d->type_ops, uint32_t);
   t.name = name;
   if (nops)
      dl_put(d, &d->type_ops, ops, nops * sizeof(uint32_t));
   dl_put(d, &d->types, &t, sizeof(t));
   return n;
}

static uint32_t dl_ptr(struct dl_mod *d, uint32_t to)
{
   return dl_type(d, DL_T_PTR, 0, to, NULL, NULL);
}

/* Workgroup memory of @words words. */
static uint32_t dl_global(struct dl_mod *d, uint32_t words)
{
   struct dl_global g;
   uint32_t n = DL_COUNT(d->globals, struct dl_global);
   g.type = dl_type(d, DL_T_ARRAY, words ? words : 1, d->t_i32, NULL, NULL);
   dl_type(d, DL_T_PTR, 3, g.type, NULL, NULL);
   g.init = DL_NONE;
   dl_put(d, &d->globals, &g, sizeof(g));
   return n | DL_GLOBAL_REF;
}

static uint32_t dl_struct(struct dl_mod *d, const char *name, const uint32_t *members, uint32_t n)
{
   return dl_type(d, DL_T_STRUCT, n, 0, members, name);
}

/* --- constants and functions --- */

/* The chain a constant is on. */
static uint32_t *dl_const_head(struct dl_mod *d, uint32_t type, unsigned kind, int64_t v)
{
   uint32_t h = (uint32_t)v ^ (uint32_t)((uint64_t)v >> 32);
   h = (h ^ (type << 2 | kind) * 0x9e3779b1u) * 0x85ebca6bu;
   return &d->const_heads[(h ^ h >> 15) & (d->nconst_heads - 1)];
}

static uint32_t dl_const(struct dl_mod *d, uint32_t type, unsigned kind, int64_t v)
{
   struct dl_const k;
   uint32_t n = DL_COUNT(d->consts, struct dl_const);
   uint32_t i, *head;

   if (n >= d->nconst_heads)
   {
      uint32_t  nheads = d->nconst_heads ? d->nconst_heads * 2 : 256;
      uint32_t *heads  = (uint32_t*)rslc_arena_zalloc(d->c, nheads * sizeof(*heads));
      if (!heads)
      {
         d->failed = true;
         return DL_CONST_REF;
      }
      d->const_heads  = heads;
      d->nconst_heads = nheads;
      for (i = 0; i < n; i++)
      {
         struct dl_const *o = DL_AT(d->consts, struct dl_const, i);
         head    = dl_const_head(d, o->type, o->kind, o->v);
         o->next = *head;
         *head   = i + 1;
      }
   }
   head = dl_const_head(d, type, kind, v);
   for (i = *head; i;)
   {
      const struct dl_const *o = DL_AT(d->consts, struct dl_const, i - 1);
      if (o->v == v && o->type == type && o->kind == kind)
         return (i - 1) | DL_CONST_REF;
      i = o->next;
   }
   k.v    = v;
   k.type = type;
   k.kind = kind;
   k.next = *head;
   dl_put(d, &d->consts, &k, sizeof(k));
   if (!d->failed)
      *head = n + 1;
   return n | DL_CONST_REF;
}

static uint32_t dl_ci(struct dl_mod *d, int32_t v)
{
   return dl_const(d, d->t_i32, DL_C_INT, v);
}

static uint32_t dl_ci8(struct dl_mod *d, int32_t v)
{
   return dl_const(d, d->t_i8, DL_C_INT, v);
}

static uint32_t dl_ci1(struct dl_mod *d, bool v)
{
   return dl_const(d, d->t_i1, DL_C_INT, v ? 1 : 0);
}

static uint32_t dl_cf(struct dl_mod *d, uint32_t bits)
{
   return dl_const(d, d->t_float, DL_C_FLOAT, (int64_t)bits);
}

static uint32_t dl_undef(struct dl_mod *d, uint32_t type)
{
   return dl_const(d, type, DL_C_UNDEF, 0);
}

static uint32_t dl_fn(struct dl_mod *d, const char *name, uint32_t type, bool decl, unsigned attr)
{
   struct dl_fn f;
   uint32_t i, n = DL_COUNT(d->fns, struct dl_fn);
   for (i = 0; i < n; i++)
      if (!strcmp(DL_AT(d->fns, struct dl_fn, i)->name, name))
         return i | DL_FN_REF;
   f.name = name;
   f.type = type;
   f.decl = decl;
   f.attr = (uint8_t)attr;
   dl_put(d, &d->fns, &f, sizeof(f));
   return n | DL_FN_REF;
}

/* --- instructions --- */

static uint32_t dl_inst(struct dl_mod *d, unsigned op, unsigned sub, uint32_t type,
      const uint32_t *ops, unsigned n, bool value)
{
   struct dl_inst in;
   in.op   = (uint8_t)op;
   in.sub  = (uint8_t)sub;
   in.n    = (uint16_t)n;
   in.type = type;
   in.ops  = DL_COUNT(d->ops, uint32_t);
   if (n)
      dl_put(d, &d->ops, ops, n * sizeof(uint32_t));
   dl_put(d, &d->insts, &in, sizeof(in));
   if (op == DL_I_BR || op == DL_I_CONDBR || op == DL_I_SWITCH || op == DL_I_RET)
      d->terminated = true;
   return value ? d->nvalues++ : DL_NONE;
}

static uint32_t dl_binop(struct dl_mod *d, unsigned code, uint32_t a, uint32_t b)
{
   uint32_t o[2];
   o[0] = a;
   o[1] = b;
   return dl_inst(d, DL_I_BINOP, code, 0, o, 2, true);
}

static uint32_t dl_cast(struct dl_mod *d, unsigned code, uint32_t a, uint32_t to)
{
   return dl_inst(d, DL_I_CAST, code, to, &a, 1, true);
}

static uint32_t dl_cmp(struct dl_mod *d, unsigned pred, uint32_t a, uint32_t b)
{
   uint32_t o[2];
   o[0] = a;
   o[1] = b;
   return dl_inst(d, DL_I_CMP, pred, 0, o, 2, true);
}

static uint32_t dl_select(struct dl_mod *d, uint32_t cond, uint32_t a, uint32_t b)
{
   uint32_t o[3];
   o[0] = a;
   o[1] = b;
   o[2] = cond;
   return dl_inst(d, DL_I_SELECT, 0, 0, o, 3, true);
}

static uint32_t dl_alloca(struct dl_mod *d, uint32_t type)
{
   return dl_inst(d, DL_I_ALLOCA, 0, type, NULL, 0, true);
}

static uint32_t dl_load(struct dl_mod *d, uint32_t ptr, uint32_t type)
{
   return dl_inst(d, DL_I_LOAD, 0, type, &ptr, 1, true);
}

static void dl_store(struct dl_mod *d, uint32_t ptr, uint32_t v)
{
   uint32_t o[2];
   o[0] = ptr;
   o[1] = v;
   dl_inst(d, DL_I_STORE, 0, 0, o, 2, false);
}

/* An element of an array on the stack. */
static uint32_t dl_gep(struct dl_mod *d, uint32_t array_type, uint32_t ptr, uint32_t index)
{
   uint32_t o[3];
   o[0] = ptr;
   o[1] = dl_ci(d, 0);
   o[2] = index;
   return dl_inst(d, DL_I_GEP, 0, array_type, o, 3, true);
}

static uint32_t dl_extract(struct dl_mod *d, uint32_t agg, uint32_t index)
{
   uint32_t o[2];
   o[0] = agg;
   o[1] = index;
   return dl_inst(d, DL_I_EXTRACT, 0, 0, o, 2, true);
}

/* An atomic operation on workgroup memory, ordered as a whole: LLVM's
 * operation number (sub), the old value is the result. */
static uint32_t dl_atomicrmw(struct dl_mod *d, unsigned op, uint32_t ptr, uint32_t x)
{
   uint32_t o[2];
   o[0] = ptr;
   o[1] = x;
   return dl_inst(d, DL_I_ATOMICRMW, op, 0, o, 2, true);
}

/* Compare and exchange on workgroup memory: the old value is the
 * result's first member. */
static uint32_t dl_cmpxchg(struct dl_mod *d, uint32_t ptr, uint32_t cmp, uint32_t x)
{
   uint32_t o[3];
   o[0] = ptr;
   o[1] = cmp;
   o[2] = x;
   return dl_inst(d, DL_I_CMPXCHG, 0, 0, o, 3, true);
}

/* A block that code will be put in later. */
static uint32_t dl_label_new(struct dl_mod *d)
{
   uint32_t unplaced = DL_NONE;
   uint32_t n = DL_COUNT(d->labels, uint32_t);
   dl_put(d, &d->labels, &unplaced, sizeof(unplaced));
   return n;
}

static void dl_br(struct dl_mod *d, uint32_t label)
{
   dl_inst(d, DL_I_BR, 0, 0, &label, 1, false);
}

static void dl_condbr(struct dl_mod *d, uint32_t cond, uint32_t yes, uint32_t no)
{
   uint32_t o[3];
   o[0] = yes;
   o[1] = no;
   o[2] = cond;
   dl_inst(d, DL_I_CONDBR, 0, 0, o, 3, false);
}

static void dl_cache_flush(struct dl_mod *d)
{
   d->gen++;
}

/* The block's code starts here; what came before falls into it. */
static void dl_label_place(struct dl_mod *d, uint32_t label)
{
   if (d->failed)
      return;
   if (!d->terminated)
      dl_br(d, label);
   *DL_AT(d->labels, uint32_t, label) = d->nblocks++;
   dl_inst(d, DL_I_LABEL, 0, 0, &label, 1, false);
   d->terminated = false;
   dl_cache_flush(d);
}

static void dl_arg(struct dl_args *a, uint32_t type, uint32_t v)
{
   if (a->n < 20)
   {
      a->t[a->n] = type;
      a->v[a->n] = v;
      a->n++;
   }
}

/* A dx.op call: the function is declared the first time it is called. */
static uint32_t dl_call(struct dl_mod *d, const char *name, uint32_t ret, const struct dl_args *a,
      unsigned attr)
{
   uint32_t o[21];
   uint32_t fnty = dl_type(d, DL_T_FUNC, a->n, ret, a->t, NULL);
   o[0] = dl_fn(d, name, fnty, true, attr);
   memcpy(o + 1, a->v, a->n * sizeof(uint32_t));
   return dl_inst(d, DL_I_CALL, attr, fnty, o, a->n + 1, ret != d->t_void);
}

/* --- metadata --- */

/* Metadata is numbered as it comes, and a name and its list take no
 * number: they are written after everything that does, as LLVM's own
 * writer has them, so that a reader that numbers by place is right too. */
static uint32_t dl_md(struct dl_mod *d, unsigned code, const uint32_t *ops, unsigned n, bool numbered)
{
   struct dl_md m;
   m.code = (uint16_t)code;
   m.n    = (uint16_t)n;
   m.ops  = DL_COUNT(d->md_ops, uint32_t);
   if (n)
      dl_put(d, &d->md_ops, ops, n * sizeof(uint32_t));
   dl_put(d, numbered ? &d->mds : &d->named, &m, sizeof(m));
   return numbered ? d->nmd++ : DL_NONE;
}

static uint32_t dl_md_str(struct dl_mod *d, const char *s)
{
   uint32_t o[64];
   unsigned n = 0;
   while (s[n] && n < 64)
   {
      o[n] = (uint8_t)s[n];
      n++;
   }
   return dl_md(d, 1 /* METADATA_STRING */, o, n, true);
}

/* A constant as metadata. */
static uint32_t dl_md_val(struct dl_mod *d, uint32_t type, uint32_t ref)
{
   uint32_t o[2];
   o[0] = type;
   o[1] = ref;
   return dl_md(d, 2 /* METADATA_VALUE */, o, 2, true);
}

static uint32_t dl_md_i32(struct dl_mod *d, int32_t v)
{
   return dl_md_val(d, d->t_i32, dl_ci(d, v));
}

static uint32_t dl_md_i8(struct dl_mod *d, int32_t v)
{
   return dl_md_val(d, d->t_i8, dl_ci8(d, v));
}

/* A node of others; DL_NONE is null. */
static uint32_t dl_md_node(struct dl_mod *d, const uint32_t *ids, unsigned n)
{
   uint32_t o[32];
   unsigned i;
   for (i = 0; i < n && i < 32; i++)
      o[i] = ids[i] == DL_NONE ? 0 : ids[i] + 1;
   return dl_md(d, 3 /* METADATA_NODE */, o, n, true);
}

static void dl_md_named(struct dl_mod *d, const char *name, const uint32_t *ids, unsigned n)
{
   uint32_t o[32];
   unsigned k = 0;
   while (name[k] && k < 32)
   {
      o[k] = (uint8_t)name[k];
      k++;
   }
   dl_md(d, 4 /* METADATA_NAME */, o, k, false);
   dl_md(d, 10 /* METADATA_NAMED_NODE */, ids, n, false);
}

/* ------------------------------------------------------------------ */
/* The bitstream                                                       */
/* ------------------------------------------------------------------ */

static void dl_bits(struct dl_mod *d, uint32_t v, unsigned n)
{
   d->cur |= v << d->cur_bits;
   if (d->cur_bits + n < 32)
   {
      d->cur_bits += n;
      return;
   }
   dl_put(d, &d->out, &d->cur, 4);
   d->cur      = d->cur_bits ? v >> (32 - d->cur_bits) : 0;
   d->cur_bits = (d->cur_bits + n) & 31;
}

static void dl_vbr(struct dl_mod *d, uint64_t v, unsigned n)
{
   uint32_t hi = 1u << (n - 1);
   while (v >= hi)
   {
      dl_bits(d, ((uint32_t)v & (hi - 1)) | hi, n);
      v >>= n - 1;
   }
   dl_bits(d, (uint32_t)v, n);
}

static void dl_align(struct dl_mod *d)
{
   if (d->cur_bits)
      dl_bits(d, 0, 32 - d->cur_bits);
}

/* Enters a block; returns where its length goes and the width left. */
static uint32_t dl_enter(struct dl_mod *d, unsigned block, unsigned *outer)
{
   uint32_t zero = 0;
   uint32_t at;
   dl_bits(d, 1 /* ENTER_SUBBLOCK */, d->width);
   dl_vbr(d, block, 8);
   dl_vbr(d, 4, 4);
   dl_align(d);
   at     = (uint32_t)(d->out.len / 4);
   dl_put(d, &d->out, &zero, 4);
   *outer   = d->width;
   d->width = 4;
   return at;
}

static void dl_leave(struct dl_mod *d, uint32_t at, unsigned outer)
{
   dl_bits(d, 0 /* END_BLOCK */, d->width);
   dl_align(d);
   if (!d->failed)
      *DL_AT(d->out, uint32_t, at) = (uint32_t)(d->out.len / 4) - at - 1;
   d->width = outer;
}

/* A record with no abbreviation: its code, its operands. */
static void dl_rec(struct dl_mod *d, unsigned code, const uint64_t *ops, unsigned n)
{
   unsigned i;
   dl_bits(d, 3 /* UNABBREV_RECORD */, d->width);
   dl_vbr(d, code, 6);
   dl_vbr(d, n, 6);
   for (i = 0; i < n; i++)
      dl_vbr(d, ops[i], 6);
}

static void dl_rec32(struct dl_mod *d, unsigned code, const uint32_t *ops, unsigned n)
{
   unsigned i;
   dl_bits(d, 3, d->width);
   dl_vbr(d, code, 6);
   dl_vbr(d, n, 6);
   for (i = 0; i < n; i++)
      dl_vbr(d, ops[i], 6);
}

static void dl_rec_str(struct dl_mod *d, unsigned code, uint64_t first, bool has_first, const char *s)
{
   size_t i, len = strlen(s);
   dl_bits(d, 3, d->width);
   dl_vbr(d, code, 6);
   dl_vbr(d, (uint64_t)len + (has_first ? 1 : 0), 6);
   if (has_first)
      dl_vbr(d, first, 6);
   for (i = 0; i < len; i++)
      dl_vbr(d, (uint8_t)s[i], 6);
}

/* A value's number in the module: functions, then constants, then the
 * function's results. */
static uint32_t dl_abs(const struct dl_mod *d, uint32_t ref)
{
   /* the globals, the functions, the constants, then the results */
   uint32_t ng = DL_COUNT(d->globals, struct dl_global);
   if ((ref & DL_GLOBAL_REF) == DL_GLOBAL_REF)
      return ref & DL_REF_MASK;
   if (ref & DL_FN_REF)
      return ng + (ref & DL_REF_MASK);
   if (ref & DL_CONST_REF)
      return ng + DL_COUNT(d->fns, struct dl_fn) + (ref & DL_REF_MASK);
   return ng + DL_COUNT(d->fns, struct dl_fn) + DL_COUNT(d->consts, struct dl_const) + ref;
}

static void dl_write_types(struct dl_mod *d)
{
   unsigned outer;
   uint32_t i, k, n = DL_COUNT(d->types, struct dl_type);
   uint32_t at = dl_enter(d, 17 /* TYPE_BLOCK_NEW */, &outer);
   uint64_t r[24];

   r[0] = n;
   dl_rec(d, 1 /* NUMENTRY */, r, 1);
   for (i = 0; i < n && !d->failed; i++)
   {
      const struct dl_type *t = DL_AT(d->types, struct dl_type, i);
      const uint32_t *ops     = DL_AT(d->type_ops, uint32_t, t->ops);
      switch (t->kind)
      {
         case DL_T_VOID:
            dl_rec(d, 2, r, 0);
            break;
         case DL_T_FLOAT:
            dl_rec(d, 3, r, 0);
            break;
         case DL_T_INT:
            r[0] = t->a;
            dl_rec(d, 7, r, 1);
            break;
         case DL_T_PTR:
            r[0] = t->b;
            r[1] = t->a;   /* the address space */
            dl_rec(d, 8, r, 2);
            break;
         case DL_T_ARRAY:
            r[0] = t->a;
            r[1] = t->b;
            dl_rec(d, 11, r, 2);
            break;
         case DL_T_STRUCT:
            dl_rec_str(d, 19 /* STRUCT_NAME */, 0, false, t->name);
            r[0] = 0;
            for (k = 0; k < t->a && k < 22; k++)
               r[1 + k] = ops[k];
            dl_rec(d, 20 /* STRUCT_NAMED */, r, 1 + k);
            break;
         default:
            r[0] = 0;
            r[1] = t->b;
            for (k = 0; k < t->a && k < 21; k++)
               r[2 + k] = ops[k];
            dl_rec(d, 21 /* FUNCTION */, r, 2 + k);
            break;
      }
   }
   dl_leave(d, at, outer);
}

static void dl_write_attrs(struct dl_mod *d)
{
   unsigned outer;
   uint32_t at = dl_enter(d, 10 /* PARAMATTR_GROUP */, &outer);
   uint64_t r[8];
   unsigned g;

   /* group, the function's own attributes, an attribute by its number:
    * noduplicate 12, nounwind 18, readnone 20, readonly 21 */
   for (g = 1; g <= 4; g++)
   {
      unsigned n = 0;
      r[n++] = g;
      r[n++] = 0xFFFFFFFFu;
      if (g == 4)
      {
         r[n++] = 0;
         r[n++] = 12;
      }
      r[n++] = 0;
      r[n++] = 18;
      if (g == 2 || g == 3)
      {
         r[n++] = 0;
         r[n++] = g == 2 ? 20 : 21;
      }
      dl_rec(d, 3, r, n);
   }
   dl_leave(d, at, outer);
   at = dl_enter(d, 9 /* PARAMATTR */, &outer);
   for (g = 1; g <= 4; g++)
   {
      r[0] = g;
      dl_rec(d, 2, r, 1);
   }
   dl_leave(d, at, outer);
}

static void dl_write_consts(struct dl_mod *d)
{
   unsigned outer;
   uint32_t i, n = DL_COUNT(d->consts, struct dl_const);
   uint32_t type = DL_NONE;
   uint32_t at;
   uint64_t r[1];

   if (!n)
      return;
   at = dl_enter(d, 11 /* CONSTANTS */, &outer);
   for (i = 0; i < n && !d->failed; i++)
   {
      const struct dl_const *k = DL_AT(d->consts, struct dl_const, i);
      if (k->type != type)
      {
         type = k->type;
         r[0] = type;
         dl_rec(d, 1 /* SETTYPE */, r, 1);
      }
      switch (k->kind)
      {
         case DL_C_INT:
            r[0] = k->v < 0 ? (((uint64_t)(-k->v)) << 1) | 1 : ((uint64_t)k->v) << 1;
            dl_rec(d, 4, r, 1);
            break;
         case DL_C_FLOAT:
            r[0] = (uint64_t)k->v & 0xFFFFFFFFu;
            dl_rec(d, 6, r, 1);
            break;
         case DL_C_UNDEF:
            dl_rec(d, 3, r, 0);
            break;
         default:
            dl_rec(d, 2, r, 0);
            break;
      }
   }
   dl_leave(d, at, outer);
}

/* The number of dx.precise among the kinds of what an instruction can
 * have attached: the first after LLVM's own. */
#define DL_MD_KIND_PRECISE 14

/* Whether a call is arithmetic a driver could do in more than one way. A
 * plain addition or product, with no fast-math flags on it, is done as
 * written already. */
static bool dl_is_arith(struct dl_mod *d, const struct dl_inst *in)
{
   const char *name;
   uint32_t fn;
   if (in->op != DL_I_CALL
         || DL_AT(d->types, struct dl_type, in->type)->b != d->t_float)
      return false;
   fn   = *DL_AT(d->ops, uint32_t, in->ops) & DL_REF_MASK;
   name = DL_AT(d->fns, struct dl_fn, fn)->name;
   return !strncmp(name, "dx.op.dot", 9) || !strncmp(name, "dx.op.tertiary", 14)
      || !strncmp(name, "dx.op.unary", 11) || !strncmp(name, "dx.op.binary", 12);
}

static void dl_write_metadata(struct dl_mod *d)
{
   unsigned outer;
   uint32_t i, n = DL_COUNT(d->mds, struct dl_md);
   uint32_t at = dl_enter(d, 15 /* METADATA */, &outer);

   for (i = 0; i < n + DL_COUNT(d->named, struct dl_md) && !d->failed; i++)
   {
      const struct dl_md *m = i < n ? DL_AT(d->mds, struct dl_md, i) : DL_AT(d->named, struct dl_md, i - n);
      const uint32_t *ops   = DL_AT(d->md_ops, uint32_t, m->ops);
      if (m->code == 2)
      {
         uint32_t r[2];
         r[0] = ops[0];
         r[1] = dl_abs(d, ops[1]);
         dl_rec32(d, 2, r, 2);
      }
      else
         dl_rec32(d, m->code, ops, m->n);
   }
   if (d->precise != DL_NONE)
      dl_rec_str(d, 6 /* METADATA_KIND */, DL_MD_KIND_PRECISE, true, "dx.precise");
   dl_leave(d, at, outer);
}

static void dl_write_function(struct dl_mod *d)
{
   unsigned outer;
   uint32_t i, k, n = DL_COUNT(d->insts, struct dl_inst);
   uint32_t at   = dl_enter(d, 12 /* FUNCTION */, &outer);
   uint32_t base = DL_COUNT(d->globals, struct dl_global) + DL_COUNT(d->fns, struct dl_fn)
      + DL_COUNT(d->consts, struct dl_const);
   uint32_t next = base;   /* the number the next result takes */
   uint64_t r[48];

   r[0] = d->nblocks;
   dl_rec(d, 1 /* DECLAREBLOCKS */, r, 1);
   for (i = 0; i < n && !d->failed; i++)
   {
      const struct dl_inst *in = DL_AT(d->insts, struct dl_inst, i);
      const uint32_t *o        = DL_AT(d->ops, uint32_t, in->ops);
#define DL_REL(ref) ((uint64_t)(next - dl_abs(d, (ref))))
      switch (in->op)
      {
         case DL_I_BINOP:
            r[0] = DL_REL(o[0]);
            r[1] = DL_REL(o[1]);
            r[2] = in->sub;
            dl_rec(d, 2, r, 3);
            next++;
            break;
         case DL_I_CAST:
            r[0] = DL_REL(o[0]);
            r[1] = in->type;
            r[2] = in->sub;
            dl_rec(d, 3, r, 3);
            next++;
            break;
         case DL_I_CMP:
            r[0] = DL_REL(o[0]);
            r[1] = DL_REL(o[1]);
            r[2] = in->sub;
            dl_rec(d, 28 /* CMP2 */, r, 3);
            next++;
            break;
         case DL_I_SELECT:
            r[0] = DL_REL(o[0]);
            r[1] = DL_REL(o[1]);
            r[2] = DL_REL(o[2]);
            dl_rec(d, 29 /* VSELECT */, r, 3);
            next++;
            break;
         case DL_I_CALL:
            r[0] = in->sub;        /* the attributes, the function's own */
            r[1] = 1u << 15;       /* the C calling convention, the type given */
            r[2] = in->type;
            r[3] = DL_REL(o[0]);
            for (k = 1; k < in->n && k < 44; k++)
               r[3 + k] = DL_REL(o[k]);
            dl_rec(d, 34, r, 3 + k);
            if (DL_AT(d->types, struct dl_type, in->type)->b != d->t_void)
               next++;
            break;
         case DL_I_ALLOCA:
            r[0] = in->type;
            r[1] = d->t_i32;
            r[2] = dl_abs(d, dl_ci(d, 1));
            r[3] = 3 | (1u << 6);  /* aligned to four bytes, the type given */
            dl_rec(d, 19, r, 4);
            next++;
            break;
         case DL_I_LOAD:
            r[0] = DL_REL(o[0]);
            r[1] = in->type;
            r[2] = 3;
            r[3] = 0;
            dl_rec(d, 20, r, 4);
            next++;
            break;
         case DL_I_STORE:
            r[0] = DL_REL(o[0]);
            r[1] = DL_REL(o[1]);
            r[2] = 3;
            r[3] = 0;
            dl_rec(d, 44, r, 4);
            break;
         case DL_I_GEP:
            r[0] = 1;
            r[1] = in->type;
            r[2] = DL_REL(o[0]);
            r[3] = DL_REL(o[1]);
            r[4] = DL_REL(o[2]);
            dl_rec(d, 43, r, 5);
            next++;
            break;
         case DL_I_EXTRACT:
            r[0] = DL_REL(o[0]);
            r[1] = o[1];
            dl_rec(d, 26, r, 2);
            next++;
            break;
         case DL_I_ATOMICRMW:
            /* the pointer, the value, the operation, not volatile,
             * sequentially consistent, across threads */
            r[0] = DL_REL(o[0]);
            r[1] = DL_REL(o[1]);
            r[2] = in->sub;
            r[3] = 0;
            r[4] = 6;
            r[5] = 1;
            dl_rec(d, 38, r, 6);
            next++;
            break;
         case DL_I_CMPXCHG:
            /* the pointer, what it is compared with, what it becomes, not
             * volatile, sequentially consistent either way, across
             * threads, strong */
            r[0] = DL_REL(o[0]);
            r[1] = DL_REL(o[1]);
            r[2] = DL_REL(o[2]);
            r[3] = 0;
            r[4] = 6;
            r[5] = 1;
            r[6] = 6;
            r[7] = 0;
            dl_rec(d, 46, r, 8);
            next++;
            break;
         case DL_I_BR:
            r[0] = *DL_AT(d->labels, uint32_t, o[0]);
            dl_rec(d, 11, r, 1);
            break;
         case DL_I_CONDBR:
            r[0] = *DL_AT(d->labels, uint32_t, o[0]);
            r[1] = *DL_AT(d->labels, uint32_t, o[1]);
            r[2] = DL_REL(o[2]);
            dl_rec(d, 11, r, 3);
            break;
         case DL_I_SWITCH:
            /* the type, the value, the default, then a value and a block a case */
            dl_bits(d, 3, d->width);
            dl_vbr(d, 12, 6);
            dl_vbr(d, (uint64_t)in->n + 1, 6);
            dl_vbr(d, d->t_i32, 6);
            dl_vbr(d, DL_REL(o[0]), 6);
            dl_vbr(d, *DL_AT(d->labels, uint32_t, o[1]), 6);
            for (k = 2; k + 1 < in->n; k += 2)
            {
               dl_vbr(d, dl_abs(d, o[k]), 6);
               dl_vbr(d, *DL_AT(d->labels, uint32_t, o[k + 1]), 6);
            }
            break;
         case DL_I_RET:
            dl_rec(d, 10, r, 0);
            break;
         default:
            break;
      }
#undef DL_REL
   }
   if (d->precise != DL_NONE)
   {
      /* the instruction by its place in the function, the kind, the node */
      unsigned inner;
      uint32_t att = dl_enter(d, 16 /* METADATA_ATTACHMENT */, &inner);
      r[1] = DL_MD_KIND_PRECISE;
      r[2] = d->precise;
      for (i = 0, k = 0; i < n && !d->failed; i++)
      {
         const struct dl_inst *in = DL_AT(d->insts, struct dl_inst, i);
         if (in->op == DL_I_LABEL)   /* a place, not an instruction */
            continue;
         if (dl_is_arith(d, in))
         {
            r[0] = k;
            dl_rec(d, 11 /* ATTACHMENT */, r, 3);
         }
         k++;
      }
      dl_leave(d, att, inner);
   }
   dl_leave(d, at, outer);
}

/* The module, as bitcode. */
static void dl_write_module(struct dl_mod *d)
{
   static const char triple[] = "dxil-ms-dx";
   static const char layout[] = RSLC_DXIL_DATALAYOUT;
   unsigned outer;
   uint32_t at, vst, i, n = DL_COUNT(d->fns, struct dl_fn);
   uint64_t r[16];

   /* an alloca's size is a constant the function writer asks for: make
    * it now, before the constants are counted */
   dl_ci(d, 1);
   for (i = 0; i < DL_COUNT(d->globals, struct dl_global); i++)
   {
      struct dl_global *g = DL_AT(d->globals, struct dl_global, i);
      g->init = dl_undef(d, g->type);
   }
   for (i = 0; i < DL_COUNT(d->labels, uint32_t); i++)
      if (*DL_AT(d->labels, uint32_t, i) == DL_NONE)
         dl_fail(d, "internal: a block with no place");
   if (!d->terminated)
      dl_fail(d, "internal: the function does not end");

   d->cur      = 0;
   d->cur_bits = 0;
   d->width    = 2;
   dl_bits(d, 'B', 8);
   dl_bits(d, 'C', 8);
   dl_bits(d, 0xC0, 8);
   dl_bits(d, 0xDE, 8);
   at   = dl_enter(d, 8 /* MODULE */, &outer);
   r[0] = 1;
   dl_rec(d, 1 /* VERSION */, r, 1);
   dl_write_attrs(d);
   dl_write_types(d);
   dl_rec_str(d, 2 /* TRIPLE */, 0, false, triple);
   dl_rec_str(d, 3 /* DATALAYOUT */, 0, false, layout);
   for (i = 0; i < DL_COUNT(d->globals, struct dl_global) && !d->failed; i++)
   {
      const struct dl_global *g = DL_AT(d->globals, struct dl_global, i);
      /* its type, address space 3 with the type given, its value,
       * internal, aligned to four bytes, no section */
      r[0] = g->type;
      r[1] = (3u << 2) | 2u;
      r[2] = (uint64_t)dl_abs(d, g->init) + 1;
      r[3] = 3;
      r[4] = 3;
      r[5] = 0;
      dl_rec(d, 7 /* GLOBALVAR */, r, 6);
   }
   for (i = 0; i < n && !d->failed; i++)
   {
      const struct dl_fn *f = DL_AT(d->fns, struct dl_fn, i);
      memset(r, 0, sizeof(r));
      r[0] = f->type;
      r[2] = f->decl;
      r[4] = f->attr;
      dl_rec(d, 8 /* FUNCTION */, r, 15);
   }
   dl_write_consts(d);
   dl_write_metadata(d);
   vst = dl_enter(d, 14 /* VALUE_SYMTAB */, &outer);
   for (i = 0; i < n && !d->failed; i++)
      dl_rec_str(d, 1 /* ENTRY */, i + DL_COUNT(d->globals, struct dl_global), true,
            DL_AT(d->fns, struct dl_fn, i)->name);
   d->width = 4;
   dl_leave(d, vst, 4);
   dl_write_function(d);
   dl_leave(d, at, 2);
   dl_align(d);
}

/* ------------------------------------------------------------------ */
/* The bytecode, read back                                             */
/* ------------------------------------------------------------------ */

/* Operand types, as rslc_dxbc.c writes them. */
#define DLO_TEMP     0
#define DLO_INPUT    1
#define DLO_OUTPUT   2
#define DLO_XTEMP    3
#define DLO_IMM32    4
#define DLO_SAMPLER  6
#define DLO_RESOURCE 7
#define DLO_CB       8
#define DLO_ODEPTH   12
#define DLO_ODEPTH_GE 38
#define DLO_ODEPTH_LE 39
#define DLO_NULL     13
#define DLO_OSTENCILREF 41
#define DLO_PRIMID   11
#define DLO_STREAM   16
#define DLO_UAV      30
#define DLO_TGSM     31
#define DLO_THREADID 32
#define DLO_GROUPID  33
#define DLO_TIDIG    34
#define DLO_TIDIG_FLAT 36
#define DLO_GSINSTANCE 37

/* A declaration, which is read where it is handled. */
#define DL_IS_DECL(op) (((op) >= 88 && (op) <= 107) || (op) == 143 \
      || ((op) >= 155 && (op) <= 162) || (op) == 206)

struct dl_opnd
{
   uint8_t  type;
   uint8_t  ncomp;      /* 0, 1 or 4 */
   uint8_t  mode;       /* 0 mask, 1 swizzle, 2 one component */
   uint8_t  mod;        /* 1 negated, 2 magnitude, 3 both */
   uint8_t  swz[4];
   uint8_t  mask;
   uint8_t  ndim;
   uint8_t  rel[3];     /* an index adds a temporary's component */
   uint8_t  rel_comp[3];
   uint32_t rel_reg[3];
   uint32_t idx[3];
   uint32_t imm[4];
};

struct dl_sig
{
   const char *name;
   uint32_t    index;
   uint32_t    sysval;
   uint32_t    comptype;   /* 1 uint, 2 int, 3 float */
   uint32_t    reg;
   uint8_t     mask;
   uint8_t     rw;
   uint8_t     interp;
   uint8_t     stream;
};

/* A component of a temporary register. */
struct dl_slot
{
   uint32_t ptr;
   uint32_t val[2];     /* its value as an i32, as a float, in the block gen[] */
   uint32_t gen[2];
   int32_t  votes;      /* uses as a float less uses as an integer */
   uint8_t  is_float;
   uint8_t  used;
};

struct dl_xtemp
{
   uint32_t ptr;
   uint32_t type;       /* the array's */
   uint32_t size;
   uint32_t comps;
};

struct dl_res
{
   uint8_t  used;
   uint8_t  dim;        /* a texture's dimension as the bytecode has it */
   uint8_t  ret;        /* a texture's values: 0 float, 1 int, 2 uint */
   uint8_t  cmp;        /* a comparing sampler */
   uint8_t  norm;       /* a written image's values: 1 unorm, 2 snorm */
   uint8_t  glc;        /* a buffer or image coherent across the device */
   uint32_t size;       /* a constant buffer's registers */
   uint32_t id;         /* its place among its kind */
   uint32_t handle;
};

#define DL_MAX_TEX 128
#define DL_MAX_SMP 32
#define DL_MAX_CB  16
#define DL_MAX_SIG 40
#define DL_MAX_NEST 64
#define DL_MAX_UAV 64
#define DL_MAX_TGSM 32

struct dl_nest
{
   uint8_t  kind;       /* 0 if, 1 loop, 2 switch */
   uint8_t  dead;       /* nothing was reachable when it began */
   uint32_t a;          /* if: where else goes; loop: its top; switch: the default */
   uint32_t end;
   uint32_t ncase;      /* switch: cases placed so far */
   uint32_t cases;      /* switch: its labels, in d->case_labels */
};

struct dl_cv
{
   struct dl_mod d;

   unsigned stage;      /* 0 pixel, 1 vertex */
   bool     precise;    /* the arithmetic is done as written: an output is invariant */
   struct dl_sig isig[DL_MAX_SIG];
   struct dl_sig osig[DL_MAX_SIG];
   unsigned nisig, nosig;

   struct dl_slot  *slots;
   uint32_t         ntemps;
   struct dl_xtemp *xtemps;
   uint32_t         nxtemps;

   struct dl_res tex[DL_MAX_TEX];
   struct dl_res smp[DL_MAX_SMP];
   struct dl_res cb[DL_MAX_CB];
   struct dl_res uav[DL_MAX_UAV];
   uint32_t ntex, nsmp, ncb, nuav;
   /* workgroup memory: its words, the global that holds them */
   struct
   {
      uint32_t words, ref;
   } tgsm[DL_MAX_TGSM];
   uint32_t threads[3];         /* a compute stage's workgroup */
   /* a geometry stage's: the primitive it takes, the strip it makes,
    * the vertices it writes at most, its instances, its streams */
   uint32_t gs_in, gs_topology, gs_max, gs_instances, gs_streams;
   bool     raw_buffers;
   bool     typed_uav_loads;
   bool     writes_depth;
   bool     writes_stencil;

   /* a constant buffer's register, read in this block */
   struct
   {
      uint32_t slot, row, gen, ref;
      uint8_t  flt;
   } cbc[8];
   unsigned cbc_next;

   /* an input's component, read in this block */
   uint32_t in_ref[DL_MAX_SIG][4];
   uint32_t in_gen[DL_MAX_SIG][4];

   /* a float and the i32 of the same bits, one cast from the other */
   uint32_t cast_i[32], cast_f[32];
   unsigned cast_next;

   /* an i32 that is all ones or zero, and the i1 it was made of */
   uint32_t bool_i32[16], bool_i1[16];
   unsigned bool_next;

   struct dl_nest nest[DL_MAX_NEST];
   unsigned nnest;
   bool     dead;       /* what is being read cannot be reached */
   struct rslc_pbuf case_labels;
   const uint32_t *prog_end;

   bool sat;            /* the instruction clamps its result to 0..1 */
};

static const uint32_t *dl_read_opnd(struct dl_cv *v, const uint32_t *p, const uint32_t *end,
      struct dl_opnd *o)
{
   uint32_t tok;
   unsigned i;

   memset(o, 0, sizeof(*o));
   if (p >= end)
   {
      dl_fail(&v->d, "a short instruction");
      return end;
   }
   tok      = *p++;
   o->ncomp = (tok & 3) == 2 ? 4 : (uint8_t)(tok & 3);
   o->mode  = (uint8_t)((tok >> 2) & 3);
   o->type  = (uint8_t)((tok >> 12) & 0xFF);
   o->ndim  = (uint8_t)((tok >> 20) & 3);
   if (o->ncomp == 4)
   {
      if (o->mode == 0)
         o->mask = (uint8_t)((tok >> 4) & 0xF);
      else if (o->mode == 1)
         for (i = 0; i < 4; i++)
            o->swz[i] = (uint8_t)((tok >> (4 + 2 * i)) & 3);
      else
         o->swz[0] = o->swz[1] = o->swz[2] = o->swz[3] = (uint8_t)((tok >> 4) & 3);
   }
   else if (o->ncomp == 1)
      o->mask = 1;
   if (tok & 0x80000000u)
   {
      uint32_t ext;
      do
      {
         if (p >= end)
            return end;
         ext = *p++;
         if ((ext & 0x3F) == 1)
            o->mod = (uint8_t)((ext >> 6) & 0xFF);
      } while (ext & 0x80000000u);
      if (o->mod > 3)
         dl_fail(&v->d, "an operand modifier this does not know");
   }
   if (o->type == DLO_IMM32)
   {
      unsigned n = o->ncomp == 4 ? 4 : 1;
      for (i = 0; i < n && p < end; i++)
         o->imm[i] = *p++;
      if (n == 1)
         o->imm[1] = o->imm[2] = o->imm[3] = o->imm[0];
      return p;
   }
   for (i = 0; i < o->ndim; i++)
   {
      unsigned rep = (tok >> (22 + 3 * i)) & 7;
      if (rep == 0 || rep == 3)
      {
         if (p >= end)
            return end;
         o->idx[i] = *p++;
      }
      if (rep == 2 || rep == 3)
      {
         struct dl_opnd r;
         p = dl_read_opnd(v, p, end, &r);
         if (r.type != DLO_TEMP || r.ndim != 1 || r.rel[0])
            dl_fail(&v->d, "an index this does not know");
         o->rel[i]      = 1;
         o->rel_reg[i]  = r.idx[0];
         o->rel_comp[i] = r.swz[0];
      }
      else if (rep != 0)
         dl_fail(&v->d, "an index this does not know");
   }
   return p;
}

/* --- casts, bit for bit --- */

static uint32_t dl_i2f(struct dl_cv *v, uint32_t x)
{
   struct dl_args a;
   unsigned i;
   if (x & DL_CONST_REF)
   {
      const struct dl_const *k = DL_AT(v->d.consts, struct dl_const, x & DL_REF_MASK);
      if (k->kind == DL_C_INT)
         return dl_cf(&v->d, (uint32_t)k->v);
   }
   for (i = 0; i < 32; i++)
      if (v->cast_i[i] == x)
         return v->cast_f[i];
   a.n = 0;
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 126));
   dl_arg(&a, v->d.t_i32, x);
   i = v->cast_next++ & 31;
   v->cast_i[i] = x;
   v->cast_f[i] = dl_call(&v->d, "dx.op.bitcastI32toF32", v->d.t_float, &a, 2);
   return v->cast_f[i];
}

static uint32_t dl_f2i(struct dl_cv *v, uint32_t x)
{
   struct dl_args a;
   unsigned i;
   if (x & DL_CONST_REF)
   {
      const struct dl_const *k = DL_AT(v->d.consts, struct dl_const, x & DL_REF_MASK);
      if (k->kind == DL_C_FLOAT)
         return dl_ci(&v->d, (int32_t)(uint32_t)k->v);
   }
   for (i = 0; i < 32; i++)
      if (v->cast_f[i] == x)
         return v->cast_i[i];
   a.n = 0;
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 127));
   dl_arg(&a, v->d.t_float, x);
   i = v->cast_next++ & 31;
   v->cast_f[i] = x;
   v->cast_i[i] = dl_call(&v->d, "dx.op.bitcastF32toI32", v->d.t_i32, &a, 2);
   return v->cast_i[i];
}

/* All ones or zero of an i1, and back. */
static uint32_t dl_mask_of(struct dl_cv *v, uint32_t i1)
{
   uint32_t x = dl_cast(&v->d, DL_SEXT, i1, v->d.t_i32);
   v->bool_i32[v->bool_next & 15] = x;
   v->bool_i1[v->bool_next & 15]  = i1;
   v->bool_next++;
   return x;
}

static uint32_t dl_nonzero(struct dl_cv *v, uint32_t x)
{
   unsigned i;
   if (x & DL_CONST_REF)
      return dl_ci1(&v->d, DL_AT(v->d.consts, struct dl_const, x & DL_REF_MASK)->v != 0);
   for (i = 0; i < 16; i++)
      if (v->bool_i32[i] == x)
         return v->bool_i1[i];
   return dl_cmp(&v->d, DL_ICMP_NE, x, dl_ci(&v->d, 0));
}

/* --- temporaries --- */

static uint32_t dl_slot_read(struct dl_cv *v, uint32_t reg, unsigned comp, bool flt)
{
   struct dl_slot *s;
   unsigned want = flt ? 1 : 0;
   if (reg >= v->ntemps)
   {
      dl_fail(&v->d, "a temporary past those declared");
      return dl_ci(&v->d, 0);
   }
   s = &v->slots[reg * 4 + comp];
   if (s->gen[want] == v->d.gen)
      return s->val[want];
   if (s->gen[want ^ 1] != v->d.gen)
   {
      unsigned own = s->is_float;
      s->val[own]  = dl_load(&v->d, s->ptr, own ? v->d.t_float : v->d.t_i32);
      s->gen[own]  = v->d.gen;
      if (own == want)
         return s->val[want];
   }
   s->val[want] = flt ? dl_i2f(v, s->val[0]) : dl_f2i(v, s->val[1]);
   s->gen[want] = v->d.gen;
   return s->val[want];
}

static void dl_slot_write(struct dl_cv *v, uint32_t reg, unsigned comp, uint32_t x, bool flt)
{
   struct dl_slot *s;
   unsigned is = flt ? 1 : 0;
   if (reg >= v->ntemps)
   {
      dl_fail(&v->d, "a temporary past those declared");
      return;
   }
   s            = &v->slots[reg * 4 + comp];
   s->val[is]   = x;
   s->gen[is]   = v->d.gen;
   s->gen[is ^ 1] = v->d.gen - 1;
   if (s->is_float != is)
   {
      s->val[is ^ 1] = flt ? dl_f2i(v, x) : dl_i2f(v, x);
      s->gen[is ^ 1] = v->d.gen;
      x              = s->val[is ^ 1];
   }
   dl_store(&v->d, s->ptr, x);
}

/* An index operand's value: its constant, and a temporary's component
 * where it has one. */
static uint32_t dl_index(struct dl_cv *v, const struct dl_opnd *o, unsigned i)
{
   uint32_t x = dl_ci(&v->d, (int32_t)o->idx[i]);
   if (o->rel[i])
   {
      uint32_t r = dl_slot_read(v, o->rel_reg[i], o->rel_comp[i], false);
      x = o->idx[i] ? dl_binop(&v->d, DL_ADD, r, x) : r;
   }
   return x;
}

static const struct dl_xtemp *dl_xtemp_of(struct dl_cv *v, uint32_t n)
{
   if (n >= v->nxtemps || !v->xtemps[n].size)
   {
      dl_fail(&v->d, "an indexable temporary that was not declared");
      return NULL;
   }
   return &v->xtemps[n];
}

/* Where a component of an element of an indexable temporary is. */
static uint32_t dl_xtemp_ptr(struct dl_cv *v, const struct dl_opnd *o, unsigned comp)
{
   const struct dl_xtemp *x = dl_xtemp_of(v, o->idx[0]);
   uint32_t at;
   if (!x)
      return dl_ci(&v->d, 0);
   if (o->rel[1])
   {
      at = dl_binop(&v->d, DL_MUL, dl_index(v, o, 1), dl_ci(&v->d, 4));
      if (comp)
         at = dl_binop(&v->d, DL_ADD, at, dl_ci(&v->d, (int32_t)comp));
   }
   else
      at = dl_ci(&v->d, (int32_t)(o->idx[1] * 4 + comp));
   return dl_gep(&v->d, x->type, x->ptr, at);
}

/* --- inputs, outputs, constant buffers --- */

static const struct dl_sig *dl_sig_at(const struct dl_sig *sig, unsigned n, uint32_t reg,
      unsigned comp, unsigned *id, unsigned *col)
{
   unsigned i, k;
   for (i = 0; i < n; i++)
   {
      if (sig[i].reg != reg || !((sig[i].mask >> comp) & 1))
         continue;
      for (k = 0; k < 4 && !((sig[i].mask >> k) & 1); k++)
         ;
      *id  = i;
      *col = comp - k;
      return &sig[i];
   }
   return NULL;
}

static uint32_t dl_input(struct dl_cv *v, uint32_t reg, unsigned comp, bool flt)
{
   unsigned id, col;
   struct dl_args a;
   uint32_t x;
   bool is_f;
   const struct dl_sig *e = dl_sig_at(v->isig, v->nisig, reg, comp, &id, &col);
   if (!e)
   {
      dl_fail(&v->d, "an input the signature does not have");
      return dl_ci(&v->d, 0);
   }
   is_f = e->comptype == 3;
   if (v->in_gen[id][col] == v->d.gen)
   {
      x = v->in_ref[id][col];
      if (is_f == flt)
         return x;
      return flt ? dl_i2f(v, x) : dl_f2i(v, x);
   }
   a.n  = 0;
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 4));
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, (int32_t)id));
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 0));
   dl_arg(&a, v->d.t_i8, dl_ci8(&v->d, (int32_t)col));
   dl_arg(&a, v->d.t_i32, dl_undef(&v->d, v->d.t_i32));
   x = dl_call(&v->d, is_f ? "dx.op.loadInput.f32" : "dx.op.loadInput.i32",
         is_f ? v->d.t_float : v->d.t_i32, &a, 2);
   v->in_ref[id][col] = x;
   v->in_gen[id][col] = v->d.gen;
   if (is_f == flt)
      return x;
   return flt ? dl_i2f(v, x) : dl_f2i(v, x);
}

/* A geometry stage's input: a register of one of the primitive's
 * vertices. */
static uint32_t dl_input_vertex(struct dl_cv *v, const struct dl_opnd *o, unsigned comp, bool flt)
{
   unsigned id, col;
   struct dl_args a;
   uint32_t x;
   bool is_f;
   const struct dl_sig *e = dl_sig_at(v->isig, v->nisig, o->idx[1], comp, &id, &col);
   if (!e)
   {
      dl_fail(&v->d, "an input the signature does not have");
      return dl_ci(&v->d, 0);
   }
   is_f = e->comptype == 3;
   a.n  = 0;
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 4));
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, (int32_t)id));
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 0));
   dl_arg(&a, v->d.t_i8, dl_ci8(&v->d, (int32_t)col));
   dl_arg(&a, v->d.t_i32, dl_index(v, o, 0));
   x = dl_call(&v->d, is_f ? "dx.op.loadInput.f32" : "dx.op.loadInput.i32",
         is_f ? v->d.t_float : v->d.t_i32, &a, 2);
   if (is_f == flt)
      return x;
   return flt ? dl_i2f(v, x) : dl_f2i(v, x);
}

static void dl_output(struct dl_cv *v, const struct dl_sig *e, unsigned id, unsigned col,
      uint32_t x, bool flt)
{
   struct dl_args a;
   bool is_f = e->comptype == 3;
   if (is_f != flt)
      x = is_f ? dl_i2f(v, x) : dl_f2i(v, x);
   a.n = 0;
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 5));
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, (int32_t)id));
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 0));
   dl_arg(&a, v->d.t_i8, dl_ci8(&v->d, (int32_t)col));
   dl_arg(&a, is_f ? v->d.t_float : v->d.t_i32, x);
   dl_call(&v->d, is_f ? "dx.op.storeOutput.f32" : "dx.op.storeOutput.i32", v->d.t_void, &a, 1);
}

static uint32_t dl_cb_read(struct dl_cv *v, const struct dl_opnd *o, unsigned comp, bool flt)
{
   struct dl_args a;
   uint32_t slot = o->idx[0];
   uint32_t ret;
   unsigned i;
   bool cached = !o->rel[1];

   if (slot >= DL_MAX_CB || !v->cb[slot].used)
   {
      dl_fail(&v->d, "a constant buffer that was not declared");
      return dl_ci(&v->d, 0);
   }
   ret = DL_NONE;
   for (i = 0; cached && i < 8; i++)
      if (v->cbc[i].gen == v->d.gen && v->cbc[i].slot == slot && v->cbc[i].row == o->idx[1]
            && v->cbc[i].flt == (uint8_t)flt)
         ret = v->cbc[i].ref;
   if (ret == DL_NONE)
   {
      a.n = 0;
      dl_arg(&a, v->d.t_i32, dl_ci(&v->d, 59));
      dl_arg(&a, v->d.t_handle, v->cb[slot].handle);
      dl_arg(&a, v->d.t_i32, dl_index(v, o, 1));
      ret = dl_call(&v->d, flt ? "dx.op.cbufferLoadLegacy.f32" : "dx.op.cbufferLoadLegacy.i32",
            flt ? v->d.t_cbret_f : v->d.t_cbret_i, &a, 3);
      if (cached)
      {
         i = v->cbc_next++ & 7;
         v->cbc[i].gen  = v->d.gen;
         v->cbc[i].slot = slot;
         v->cbc[i].row  = o->idx[1];
         v->cbc[i].flt  = (uint8_t)flt;
         v->cbc[i].ref  = ret;
      }
   }
   return dl_extract(&v->d, ret, comp);
}

/* A semantic's name, whatever its case, as DXIL's number for it. */
static unsigned dl_semantic_kind(const char *name)
{
   static const struct
   {
      const char *name;
      unsigned    kind;
   } kinds[] = {
      { "sv_vertexid", 1 }, { "sv_instanceid", 2 }, { "sv_position", 3 },
      { "sv_rendertargetarrayindex", 4 }, { "sv_viewportarrayindex", 5 },
      { "sv_clipdistance", 6 }, { "sv_culldistance", 7 }, { "sv_primitiveid", 10 },
      { "sv_sampleindex", 12 }, { "sv_isfrontface", 13 }, { "sv_coverage", 14 },
      { "sv_target", 16 }, { "sv_depth", 17 }, { "sv_depthlessequal", 18 },
      { "sv_depthgreaterequal", 19 }, { "sv_stencilref", 20 }
   };
   unsigned i, k;
   for (i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
   {
      for (k = 0; name[k] && kinds[i].name[k]; k++)
      {
         char ch = name[k];
         if (ch >= 'A' && ch <= 'Z')
            ch = (char)(ch - 'A' + 'a');
         if (ch != kinds[i].name[k])
            break;
      }
      if (!name[k] && !kinds[i].name[k])
         return kinds[i].kind;
   }
   return 0;
}

/* The system value a signature part names for a semantic kind. */
static uint32_t dl_kind_sysval(unsigned kind)
{
   static const uint8_t sv[21] = {
      0, 6, 8, 1, 4, 5, 2, 3, 0, 0, 7, 0, 10, 9, 66, 70, 64, 65, 68, 67, 69
   };
   return kind < 21 ? sv[kind] : 0;
}

/* Whether an element of this kind takes no register of the signature. */
static bool dl_not_packed(unsigned stage, bool input, unsigned kind)
{
   if (stage != 0)
      return false;
   if (input)
      return kind == 12 || kind == 14 || kind == 15;
   return kind == 14 || (kind >= 17 && kind <= 20);
}

/* --- operands --- */

static uint32_t dl_unary_f(struct dl_cv *v, unsigned code, uint32_t x)
{
   struct dl_args a;
   a.n = 0;
   dl_arg(&a, v->d.t_i32, dl_ci(&v->d, (int32_t)code));
   dl_arg(&a, v->d.t_float, x);
   return dl_call(&v->d, "dx.op.unary.f32", v->d.t_float, &a, 2);
}

/* The component a source gives the destination's component k. */
/* A value the stage is given by what it is: its thread's ids, its
 * primitive's, its instance's. */
static uint32_t dl_system_value(struct dl_cv *v, unsigned type, unsigned comp)
{
   struct dl_mod *d = &v->d;
   struct dl_args a;
   const char *name;
   unsigned code;
   bool has_comp = true;
   switch (type)
   {
      case DLO_THREADID:   code = 93; name = "dx.op.threadId.i32"; break;
      case DLO_GROUPID:    code = 94; name = "dx.op.groupId.i32"; break;
      case DLO_TIDIG:      code = 95; name = "dx.op.threadIdInGroup.i32"; break;
      case DLO_TIDIG_FLAT: code = 96; name = "dx.op.flattenedThreadIdInGroup.i32"; has_comp = false; break;
      case DLO_PRIMID:     code = 108; name = "dx.op.primitiveID.i32"; has_comp = false; break;
      default:             code = 100; name = "dx.op.gsInstanceID.i32"; has_comp = false; break;
   }
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)code));
   if (has_comp)
      dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)(comp < 3 ? comp : 0)));
   return dl_call(d, name, d->t_i32, &a, 2);
}

static unsigned dl_src_comp(const struct dl_opnd *o, unsigned k)
{
   if (o->ncomp != 4)
      return 0;
   return o->mode == 0 ? k : o->swz[k];
}

/* A source's value for the destination's component k, as a float or
 * as an i32. */
static uint32_t dl_src(struct dl_cv *v, const struct dl_opnd *o, unsigned k, bool flt)
{
   unsigned comp = dl_src_comp(o, k);
   uint32_t x;

   switch (o->type)
   {
      case DLO_IMM32:
         x = flt ? dl_cf(&v->d, o->imm[o->ncomp == 4 ? k : 0])
            : dl_ci(&v->d, (int32_t)o->imm[o->ncomp == 4 ? k : 0]);
         break;
      case DLO_TEMP:
         x = dl_slot_read(v, o->idx[0], comp, flt);
         break;
      case DLO_XTEMP:
      {
         const struct dl_xtemp *t = dl_xtemp_of(v, o->idx[0]);
         x = dl_load(&v->d, dl_xtemp_ptr(v, o, comp), v->d.t_i32);
         if (t && flt)
            x = dl_i2f(v, x);
         break;
      }
      case DLO_INPUT:
         if (o->ndim == 2 && v->stage == 2 && !o->rel[1])
         {
            /* a geometry stage's: [vertex][register] */
            x = dl_input_vertex(v, o, comp, flt);
            break;
         }
         if (o->ndim != 1 || o->rel[0])
         {
            dl_fail(&v->d, "an input this does not know");
            return dl_ci(&v->d, 0);
         }
         x = dl_input(v, o->idx[0], comp, flt);
         break;
      case DLO_THREADID:
      case DLO_GROUPID:
      case DLO_TIDIG:
      case DLO_TIDIG_FLAT:
      case DLO_PRIMID:
      case DLO_GSINSTANCE:
         x = dl_system_value(v, o->type, comp);
         if (flt)
            x = dl_i2f(v, x);
         break;
      case DLO_CB:
         x = dl_cb_read(v, o, comp, flt);
         break;
      default:
         dl_fail(&v->d, "a source operand this does not know");
         return dl_ci(&v->d, 0);
   }
   if (o->mod & 2)
   {
      if (!flt)
         dl_fail(&v->d, "the magnitude of an integer");
      else
         x = dl_unary_f(v, 6 /* FAbs */, x);
   }
   if (o->mod & 1)
      x = flt ? dl_binop(&v->d, DL_SUB, dl_cf(&v->d, 0x80000000u), x)
         : dl_binop(&v->d, DL_SUB, dl_ci(&v->d, 0), x);
   return x;
}

/* Writes a destination's component. */
static void dl_dst(struct dl_cv *v, const struct dl_opnd *o, unsigned comp, uint32_t x, bool flt)
{
   if (v->sat)
   {
      if (!flt)
         x = dl_i2f(v, x);
      x   = dl_unary_f(v, 7 /* Saturate */, x);
      flt = true;
   }
   switch (o->type)
   {
      case DLO_TEMP:
         dl_slot_write(v, o->idx[0], comp, x, flt);
         break;
      case DLO_XTEMP:
         dl_store(&v->d, dl_xtemp_ptr(v, o, comp), flt ? dl_f2i(v, x) : x);
         break;
      case DLO_OUTPUT:
      {
         unsigned id, col;
         const struct dl_sig *e = dl_sig_at(v->osig, v->nosig, o->idx[0], comp, &id, &col);
         if (!e)
            dl_fail(&v->d, "an output the signature does not have");
         else
            dl_output(v, e, id, col, x, flt);
         break;
      }
      case DLO_ODEPTH:
      case DLO_ODEPTH_GE:
      case DLO_ODEPTH_LE:
      case DLO_OSTENCILREF:
      {
         /* an output with no register: found by what it is */
         unsigned i, kind = o->type == DLO_ODEPTH ? 17
            : o->type == DLO_ODEPTH_LE ? 18 : o->type == DLO_ODEPTH_GE ? 19 : 20;
         for (i = 0; i < v->nosig; i++)
            if (v->osig[i].reg == 0xFFFFFFFFu && dl_semantic_kind(v->osig[i].name) == kind)
               break;
         if (i == v->nosig)
            dl_fail(&v->d, "a depth or stencil output the signature does not have");
         else
            dl_output(v, &v->osig[i], i, 0, x, flt);
         break;
      }
      case DLO_NULL:
         break;
      default:
         dl_fail(&v->d, "a destination operand this does not know");
         break;
   }
}

/* ------------------------------------------------------------------ */
/* Instructions                                                        */
/* ------------------------------------------------------------------ */

/* An instruction that works a component at a time on operands of one
 * type: how it is written. */
enum
{
   DLF_BIN = 1, DLF_SHIFT, DLF_UN_DX, DLF_BIN_DX, DLF_TER_DX, DLF_CMP, DLF_CAST, DLF_BITS,
   DLF_NEG, DLF_NOT, DLF_RCP, DLF_F2H, DLF_H2F
};

struct dl_desc
{
   uint8_t  form;
   uint8_t  nsrc;
   uint8_t  sflt;    /* the sources are floats */
   uint8_t  dflt;    /* the result is a float */
   uint16_t code;
};

static bool dl_simple(unsigned op, struct dl_desc *x)
{
#define DL_D(f, n, s, dd, c) x->form = f; x->nsrc = n; x->sflt = s; x->dflt = dd; x->code = c; return true
   switch (op)
   {
      case 0:   DL_D(DLF_BIN, 2, 1, 1, DL_ADD);
      case 14:  DL_D(DLF_BIN, 2, 1, 1, DL_SDIV);
      case 56:  DL_D(DLF_BIN, 2, 1, 1, DL_MUL);
      case 30:  DL_D(DLF_BIN, 2, 0, 0, DL_ADD);
      case 1:   DL_D(DLF_BIN, 2, 0, 0, DL_AND);
      case 60:  DL_D(DLF_BIN, 2, 0, 0, DL_OR);
      case 87:  DL_D(DLF_BIN, 2, 0, 0, DL_XOR);
      case 41:  DL_D(DLF_SHIFT, 2, 0, 0, DL_SHL);
      case 42:  DL_D(DLF_SHIFT, 2, 0, 0, DL_ASHR);
      case 85:  DL_D(DLF_SHIFT, 2, 0, 0, DL_LSHR);
      case 51:  DL_D(DLF_BIN_DX, 2, 1, 1, 36);
      case 52:  DL_D(DLF_BIN_DX, 2, 1, 1, 35);
      case 36:  DL_D(DLF_BIN_DX, 2, 0, 0, 37);
      case 37:  DL_D(DLF_BIN_DX, 2, 0, 0, 38);
      case 83:  DL_D(DLF_BIN_DX, 2, 0, 0, 39);
      case 84:  DL_D(DLF_BIN_DX, 2, 0, 0, 40);
      case 50:  DL_D(DLF_TER_DX, 3, 1, 1, 46);
      case 35:  DL_D(DLF_TER_DX, 3, 0, 0, 48);
      case 82:  DL_D(DLF_TER_DX, 3, 0, 0, 49);
      case 138: DL_D(DLF_TER_DX, 3, 0, 0, 52);
      case 139: DL_D(DLF_TER_DX, 3, 0, 0, 51);
      case 25:  DL_D(DLF_UN_DX, 1, 1, 1, 21);
      case 26:  DL_D(DLF_UN_DX, 1, 1, 1, 22);
      case 47:  DL_D(DLF_UN_DX, 1, 1, 1, 23);
      case 75:  DL_D(DLF_UN_DX, 1, 1, 1, 24);
      case 68:  DL_D(DLF_UN_DX, 1, 1, 1, 25);
      case 64:  DL_D(DLF_UN_DX, 1, 1, 1, 26);
      case 65:  DL_D(DLF_UN_DX, 1, 1, 1, 27);
      case 66:  DL_D(DLF_UN_DX, 1, 1, 1, 28);
      case 67:  DL_D(DLF_UN_DX, 1, 1, 1, 29);
      case 11:
      case 122: DL_D(DLF_UN_DX, 1, 1, 1, 83);
      case 12:
      case 124: DL_D(DLF_UN_DX, 1, 1, 1, 84);
      case 123: DL_D(DLF_UN_DX, 1, 1, 1, 85);
      case 125: DL_D(DLF_UN_DX, 1, 1, 1, 86);
      case 141: DL_D(DLF_UN_DX, 1, 0, 0, 30);
      case 134: DL_D(DLF_BITS, 1, 0, 0, 31);
      case 136: DL_D(DLF_BITS, 1, 0, 0, 32);
      case 135: DL_D(DLF_BITS, 1, 0, 0, 33);
      case 137: DL_D(DLF_BITS, 1, 0, 0, 34);
      case 24:  DL_D(DLF_CMP, 2, 1, 0, DL_FCMP_OEQ);
      case 57:  DL_D(DLF_CMP, 2, 1, 0, DL_FCMP_UNE);
      case 49:  DL_D(DLF_CMP, 2, 1, 0, DL_FCMP_OLT);
      case 29:  DL_D(DLF_CMP, 2, 1, 0, DL_FCMP_OGE);
      case 32:  DL_D(DLF_CMP, 2, 0, 0, DL_ICMP_EQ);
      case 39:  DL_D(DLF_CMP, 2, 0, 0, DL_ICMP_NE);
      case 33:  DL_D(DLF_CMP, 2, 0, 0, DL_ICMP_SGE);
      case 34:  DL_D(DLF_CMP, 2, 0, 0, DL_ICMP_SLT);
      case 79:  DL_D(DLF_CMP, 2, 0, 0, DL_ICMP_ULT);
      case 80:  DL_D(DLF_CMP, 2, 0, 0, DL_ICMP_UGE);
      case 27:  DL_D(DLF_CAST, 1, 1, 0, DL_FPTOSI);
      case 28:  DL_D(DLF_CAST, 1, 1, 0, DL_FPTOUI);
      case 43:  DL_D(DLF_CAST, 1, 0, 1, DL_SITOFP);
      case 86:  DL_D(DLF_CAST, 1, 0, 1, DL_UITOFP);
      case 40:  DL_D(DLF_NEG, 1, 0, 0, 0);
      case 59:  DL_D(DLF_NOT, 1, 0, 0, 0);
      case 129: DL_D(DLF_RCP, 1, 1, 1, 0);
      case 130: DL_D(DLF_F2H, 1, 1, 0, 130);
      case 131: DL_D(DLF_H2F, 1, 0, 1, 131);
      default:
         break;
   }
#undef DL_D
   return false;
}

static uint32_t dl_simple_one(struct dl_cv *v, const struct dl_desc *x, const uint32_t *s)
{
   struct dl_mod *d = &v->d;
   struct dl_args a;
   uint32_t t = x->sflt ? d->t_float : d->t_i32;
   unsigned i;

   switch (x->form)
   {
      case DLF_BIN:
         return dl_binop(d, x->code, s[0], s[1]);
      case DLF_SHIFT:
         return dl_binop(d, x->code, s[0], dl_binop(d, DL_AND, s[1], dl_ci(d, 31)));
      case DLF_CMP:
         return dl_mask_of(v, dl_cmp(d, x->code, s[0], s[1]));
      case DLF_CAST:
         return dl_cast(d, x->code, s[0], x->dflt ? d->t_float : d->t_i32);
      case DLF_NEG:
         return dl_binop(d, DL_SUB, dl_ci(d, 0), s[0]);
      case DLF_NOT:
         return dl_binop(d, DL_XOR, s[0], dl_ci(d, -1));
      case DLF_RCP:
         return dl_binop(d, DL_SDIV, dl_cf(d, 0x3F800000u), s[0]);
      default:
         break;
   }
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, x->code));
   for (i = 0; i < x->nsrc; i++)
      dl_arg(&a, t, s[i]);
   switch (x->form)
   {
      case DLF_UN_DX:
         return dl_call(d, x->sflt ? "dx.op.unary.f32" : "dx.op.unary.i32", t, &a, 2);
      case DLF_BITS:
         return dl_call(d, "dx.op.unaryBits.i32", d->t_i32, &a, 2);
      case DLF_BIN_DX:
         return dl_call(d, x->sflt ? "dx.op.binary.f32" : "dx.op.binary.i32", t, &a, 2);
      case DLF_TER_DX:
         return dl_call(d, x->sflt ? "dx.op.tertiary.f32" : "dx.op.tertiary.i32", t, &a, 2);
      case DLF_F2H:
         return dl_call(d, "dx.op.legacyF32ToF16", d->t_i32, &a, 2);
      default:
         return dl_call(d, "dx.op.legacyF16ToF32", d->t_float, &a, 2);
   }
}

static void dl_write4(struct dl_cv *v, const struct dl_opnd *dst, const uint32_t *x, bool flt)
{
   unsigned c;
   for (c = 0; c < 4; c++)
      if ((dst->mask >> c) & 1)
         dl_dst(v, dst, c, x[c], flt);
}

/* What a destination's component is kept as, for an instruction that
 * moves bits whatever they are. */
static bool dl_prefers_float(const struct dl_cv *v, const struct dl_opnd *dst, unsigned comp)
{
   unsigned id, col;
   const struct dl_sig *e;
   switch (dst->type)
   {
      case DLO_TEMP:
         return dst->idx[0] < v->ntemps && v->slots[dst->idx[0] * 4 + comp].is_float;
      case DLO_OUTPUT:
         e = dl_sig_at(v->osig, v->nosig, dst->idx[0], comp, &id, &col);
         return e && e->comptype == 3;
      case DLO_ODEPTH:
      case DLO_ODEPTH_GE:
      case DLO_ODEPTH_LE:
         return true;
      default:
         return false;   /* the stencil reference too: an integer */
   }
}

static const struct dl_res *dl_tex_of(struct dl_cv *v, const struct dl_opnd *o)
{
   if (o->type != DLO_RESOURCE || o->idx[0] >= DL_MAX_TEX || !v->tex[o->idx[0]].used)
   {
      dl_fail(&v->d, "a texture that was not declared");
      return NULL;
   }
   return &v->tex[o->idx[0]];
}

static const struct dl_res *dl_smp_of(struct dl_cv *v, const struct dl_opnd *o)
{
   if (o->type != DLO_SAMPLER || o->idx[0] >= DL_MAX_SMP || !v->smp[o->idx[0]].used)
   {
      dl_fail(&v->d, "a sampler that was not declared");
      return NULL;
   }
   return &v->smp[o->idx[0]];
}

/* A texture's coordinates and the offsets it can take, by the
 * dimension the bytecode declares: buffer 1, 1D 2, 2D 3, 2DMS 4, 3D 5,
 * cube 6, 1D array 7, 2D array 8, 2DMS array 9, cube array 10. */
static unsigned dl_dim_coords(unsigned dim)
{
   static const uint8_t n[12] = { 0, 1, 1, 2, 2, 3, 3, 2, 3, 3, 4, 1 };
   return dim < 12 ? n[dim] : 0;
}

static unsigned dl_dim_offsets(unsigned dim)
{
   static const uint8_t n[12] = { 0, 0, 1, 2, 2, 3, 0, 1, 2, 2, 0, 0 };
   return dim < 12 ? n[dim] : 0;
}

/* sample and its kin: destination, coordinates, texture, sampler, then
 * what the kind adds. */
static void dl_sample(struct dl_cv *v, unsigned op, const struct dl_opnd *o, const int *offs,
      bool has_offs)
{
   struct dl_mod *d = &v->d;
   const struct dl_res *t = dl_tex_of(v, &o[2]);
   const struct dl_res *s = dl_smp_of(v, &o[3]);
   struct dl_args a;
   const char *name;
   unsigned code, i, nc, no;
   uint32_t ret, x[4];
   uint32_t undef_f = dl_undef(d, d->t_float);
   uint32_t undef_i = dl_undef(d, d->t_i32);
   bool compare = op == 70 || op == 71;

   if (!t || !s)
      return;
   if (t->ret)
   {
      /* Direct3D filters only what reads as float */
      dl_fail(d, "a texture of integers sampled through a sampler");
      return;
   }
   switch (op)
   {
      case 69: code = 60; name = "dx.op.sample.f32"; break;
      case 74: code = 61; name = "dx.op.sampleBias.f32"; break;
      case 72: code = 62; name = "dx.op.sampleLevel.f32"; break;
      case 73: code = 63; name = "dx.op.sampleGrad.f32"; break;
      case 70: code = 64; name = "dx.op.sampleCmp.f32"; break;
      default: code = 65; name = "dx.op.sampleCmpLevelZero.f32"; break;
   }
   nc  = dl_dim_coords(t->dim);
   no  = dl_dim_offsets(t->dim);
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)code));
   dl_arg(&a, d->t_handle, t->handle);
   dl_arg(&a, d->t_handle, s->handle);
   for (i = 0; i < 4; i++)
      dl_arg(&a, d->t_float, i < nc ? dl_src(v, &o[1], i, true) : undef_f);
   for (i = 0; i < 3; i++)
      dl_arg(&a, d->t_i32, i < no ? dl_ci(d, has_offs ? offs[i] : 0) : undef_i);
   switch (op)
   {
      case 69:
         dl_arg(&a, d->t_float, undef_f);
         break;
      case 74:
         dl_arg(&a, d->t_float, dl_src(v, &o[4], 0, true));
         dl_arg(&a, d->t_float, undef_f);
         break;
      case 72:
         dl_arg(&a, d->t_float, dl_src(v, &o[4], 0, true));
         break;
      case 73:
         for (i = 0; i < 3; i++)
            dl_arg(&a, d->t_float, i < no || (i < nc && t->dim == 6) ? dl_src(v, &o[4], i, true) : undef_f);
         for (i = 0; i < 3; i++)
            dl_arg(&a, d->t_float, i < no || (i < nc && t->dim == 6) ? dl_src(v, &o[5], i, true) : undef_f);
         dl_arg(&a, d->t_float, undef_f);
         break;
      case 70:
         dl_arg(&a, d->t_float, dl_src(v, &o[4], 0, true));
         dl_arg(&a, d->t_float, undef_f);
         break;
      default:
         dl_arg(&a, d->t_float, dl_src(v, &o[4], 0, true));
         break;
   }
   ret = dl_call(d, name, d->t_resret_f, &a, 3);
   for (i = 0; i < 4; i++)
      if ((o[0].mask >> i) & 1)
         x[i] = dl_extract(d, ret, compare ? 0 : dl_src_comp(&o[2], i));
   dl_write4(v, &o[0], x, true);
}

/* ld, ld_ms and ld_raw: a texel, a sample, words of a buffer. */
static void dl_load_texel(struct dl_cv *v, unsigned op, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   const struct dl_res *t = dl_tex_of(v, &o[2]);
   struct dl_args a;
   unsigned i, nc;
   uint32_t ret, x[4];
   uint32_t undef_i = dl_undef(d, d->t_i32);
   bool flt;

   if (!t)
      return;
   flt = t->ret == 0 && t->dim != 11;
   a.n = 0;
   if (t->dim == 1 || t->dim == 11)
   {
      dl_arg(&a, d->t_i32, dl_ci(d, 68));
      dl_arg(&a, d->t_handle, t->handle);
      dl_arg(&a, d->t_i32, dl_src(v, &o[1], 0, false));
      dl_arg(&a, d->t_i32, undef_i);
      ret = dl_call(d, flt ? "dx.op.bufferLoad.f32" : "dx.op.bufferLoad.i32",
            flt ? d->t_resret_f : d->t_resret_i, &a, 3);
   }
   else
   {
      nc = dl_dim_coords(t->dim);
      dl_arg(&a, d->t_i32, dl_ci(d, 66));
      dl_arg(&a, d->t_handle, t->handle);
      dl_arg(&a, d->t_i32, op == 46 ? dl_src(v, &o[3], 0, false) : dl_src(v, &o[1], 3, false));
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_i32, i < nc ? dl_src(v, &o[1], i, false) : undef_i);
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_i32, undef_i);
      ret = dl_call(d, flt ? "dx.op.textureLoad.f32" : "dx.op.textureLoad.i32",
            flt ? d->t_resret_f : d->t_resret_i, &a, 3);
   }
   for (i = 0; i < 4; i++)
      if ((o[0].mask >> i) & 1)
         x[i] = dl_extract(d, ret, dl_src_comp(&o[2], i));
   dl_write4(v, &o[0], x, flt);
}

/* resinfo and bufinfo: a texture's size. */
static void dl_dimensions(struct dl_cv *v, unsigned op, uint32_t tok, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   const struct dl_opnd *to = op == 121 ? &o[1] : &o[2];
   const struct dl_res *t   = dl_tex_of(v, to);
   struct dl_args a;
   unsigned i, how = op == 121 ? 2 : (tok >> 11) & 3;
   uint32_t ret, x[4];

   if (!t)
      return;
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, 72));
   dl_arg(&a, d->t_handle, t->handle);
   dl_arg(&a, d->t_i32, op == 121 ? dl_undef(d, d->t_i32) : dl_src(v, &o[1], 0, false));
   ret = dl_call(d, "dx.op.getDimensions", d->t_dims, &a, 3);
   for (i = 0; i < 4; i++)
   {
      /* the components a shape has, as the bytecode's dimension codes
       * number them; the others read 0 */
      static const uint8_t has[12] = { 0, 1, 9, 11, 11, 15, 11, 11, 15, 15, 15, 1 };
      unsigned f;
      if (!((o[0].mask >> i) & 1))
         continue;
      f = dl_src_comp(to, i);
      if (!(((t->dim < 12 ? has[t->dim] : 15u) >> f) & 1))
      {
         x[i] = how != 2 ? dl_cf(d, 0) : dl_ci(d, 0);
         continue;
      }
      x[i] = dl_extract(d, ret, f);
      if (how != 2)
      {
         x[i] = dl_cast(d, DL_UITOFP, x[i], d->t_float);
         if (how == 1 && f < 3)
            x[i] = dl_binop(d, DL_SDIV, dl_cf(d, 0x3F800000u), x[i]);
      }
   }
   dl_write4(v, &o[0], x, how != 2);
}

static void dl_gather(struct dl_cv *v, const struct dl_opnd *o, const int *offs, bool has_offs)
{
   struct dl_mod *d = &v->d;
   const struct dl_res *t = dl_tex_of(v, &o[2]);
   const struct dl_res *s = dl_smp_of(v, &o[3]);
   struct dl_args a;
   unsigned i, nc;
   uint32_t ret, x[4];
   bool flt;

   if (!t || !s)
      return;
   flt = t->ret == 0;
   nc  = dl_dim_coords(t->dim);
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, 73));
   dl_arg(&a, d->t_handle, t->handle);
   dl_arg(&a, d->t_handle, s->handle);
   for (i = 0; i < 4; i++)
      dl_arg(&a, d->t_float, i < nc ? dl_src(v, &o[1], i, true) : dl_undef(d, d->t_float));
   for (i = 0; i < 2; i++)
      dl_arg(&a, d->t_i32, t->dim == 3 || t->dim == 8 ? dl_ci(d, has_offs ? offs[i] : 0)
            : dl_undef(d, d->t_i32));
   dl_arg(&a, d->t_i32, dl_ci(d, o[3].swz[0]));
   ret = dl_call(d, flt ? "dx.op.textureGather.f32" : "dx.op.textureGather.i32",
         flt ? d->t_resret_f : d->t_resret_i, &a, 3);
   for (i = 0; i < 4; i++)
      if ((o[0].mask >> i) & 1)
         x[i] = dl_extract(d, ret, dl_src_comp(&o[2], i));
   dl_write4(v, &o[0], x, flt);
}

static void dl_lod(struct dl_cv *v, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   const struct dl_res *t = dl_tex_of(v, &o[2]);
   const struct dl_res *s = dl_smp_of(v, &o[3]);
   uint32_t x[4], both[2];
   unsigned i, k, nc;

   if (!t || !s)
      return;
   nc = dl_dim_coords(t->dim);
   if (t->dim == 7 || t->dim == 8 || t->dim == 10)
      nc--;   /* the layer is no coordinate here */
   for (k = 0; k < 2; k++)
   {
      struct dl_args a;
      a.n = 0;
      dl_arg(&a, d->t_i32, dl_ci(d, 81));
      dl_arg(&a, d->t_handle, t->handle);
      dl_arg(&a, d->t_handle, s->handle);
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_float, i < nc ? dl_src(v, &o[1], i, true) : dl_undef(d, d->t_float));
      dl_arg(&a, d->t_i1, dl_ci1(d, k == 0));
      both[k] = dl_call(d, "dx.op.calculateLOD.f32", d->t_float, &a, 3);
   }
   for (i = 0; i < 4; i++)
   {
      unsigned f = dl_src_comp(&o[2], i);
      x[i] = f < 2 ? both[f] : dl_cf(d, 0);
   }
   dl_write4(v, &o[0], x, true);
}

/* The enclosing loop or switch a break leaves, the loop a continue
 * goes round. */
static struct dl_nest *dl_nest_for(struct dl_cv *v, bool loop_only)
{
   unsigned i = v->nnest;
   while (i--)
      if (v->nest[i].kind == 1 || (!loop_only && v->nest[i].kind == 2))
         return &v->nest[i];
   dl_fail(&v->d, "a break or continue outside a loop");
   return NULL;
}

/* An instruction's test: whether its operand is non-zero, or zero. */
static uint32_t dl_test(struct dl_cv *v, uint32_t tok, const struct dl_opnd *o)
{
   uint32_t x = dl_src(v, o, 0, false);
   uint32_t is = dl_nonzero(v, x);
   if (tok & (1u << 18))
      return is;
   return dl_binop(&v->d, DL_XOR, is, dl_ci1(&v->d, true));
}

struct dl_ins
{
   uint32_t        tok;
   unsigned        op;
   unsigned        nops;
   struct dl_opnd  o[8];
   int             offs[3];
   bool            has_offs;
   const uint32_t *next;
};

/* How many operands an instruction has. */
static unsigned dl_operand_count(unsigned op)
{
   struct dl_desc x;
   if (dl_simple(op, &x))
      return 1u + x.nsrc;
   switch (op)
   {
      case 54: return 2;                       /* mov */
      case 55: return 4;                       /* movc */
      case 15: case 16: case 17: return 3;     /* dp */
      case 77: return 3;                       /* sincos */
      case 78: case 81: case 38: case 132: case 133: return 4;   /* udiv umul imul uaddc usubb */
      case 140: return 5;                      /* bfi */
      case 13: case 31: case 3: case 8: case 63: case 76: case 6: return 1;
      case 69: return 4;                       /* sample */
      case 74: case 72: case 70: case 71: return 5;
      case 73: return 6;
      case 45: return 3;                       /* ld */
      case 46: return 4;                       /* ld_ms */
      case 165: return 3;                      /* ld_raw */
      case 163: case 164: case 166: return 3;  /* ld_uav_typed store_uav_typed store_raw */
      case 169: case 170: case 171: case 173: case 174: case 175: case 176: case 177:
         return 3;                             /* atomic_* */
      case 172: return 4;                      /* atomic_cmp_store */
      case 180: case 181: case 182: case 183: case 184: case 186: case 187: case 188: case 189:
         return 4;                             /* imm_atomic_* */
      case 185: return 5;                      /* imm_atomic_cmp_exch */
      case 117: case 118: return 1;            /* emit_stream cut_stream */
      case 61: return 3;                       /* resinfo */
      case 111: return 2;                      /* sampleinfo */
      case 121: return 2;                      /* bufinfo */
      case 109: return 4;                      /* gather4 */
      case 108: return 4;                      /* lod */
      default: return 0;
   }
}

static bool dl_read_ins(struct dl_cv *v, const uint32_t *p, const uint32_t *end, struct dl_ins *in)
{
   uint32_t tok, len;
   const uint32_t *q;
   unsigned i;

   tok      = *p;
   in->tok  = tok;
   in->op   = tok & 0x7FF;
   len      = in->op == 53 ? (p + 1 < end ? p[1] : 0) : (tok >> 24) & 0x7F;
   in->nops = 0;
   in->has_offs = false;
   in->offs[0]  = in->offs[1] = in->offs[2] = 0;
   if (!len || p + len > end)
   {
      dl_fail(&v->d, "a program that ends inside an instruction");
      return false;
   }
   in->next = p + len;
   q        = p + 1;
   if (in->op == 53)
      return true;
   if (tok & 0x80000000u)
   {
      uint32_t ext;
      do
      {
         if (q >= in->next)
            return true;
         ext = *q++;
         if ((ext & 0x3F) == 1)
         {
            for (i = 0; i < 3; i++)
            {
               int o = (int)((ext >> (9 + 4 * i)) & 0xF);
               in->offs[i] = o >= 8 ? o - 16 : o;
            }
            in->has_offs = true;
         }
      } while (ext & 0x80000000u);
   }
   /* a declaration's operands are read where it is handled */
   if (DL_IS_DECL(in->op))
      return true;
   in->nops = dl_operand_count(in->op);
   for (i = 0; i < in->nops && !v->d.failed; i++)
      q = dl_read_opnd(v, q, in->next, &in->o[i]);
   return !v->d.failed;
}

static void dl_vote(struct dl_cv *v, const struct dl_opnd *o, bool dst, int vote)
{
   unsigned c;
   if (o->type != DLO_TEMP || o->idx[0] >= v->ntemps)
      return;
   for (c = 0; c < 4; c++)
   {
      unsigned comp;
      if (dst)
      {
         if (!((o->mask >> c) & 1))
            continue;
         comp = c;
      }
      else
         comp = dl_src_comp(o, c);
      v->slots[o->idx[0] * 4 + comp].votes += vote;
   }
}

/* One instruction of the program. */
/* --- buffers and images written to, workgroup memory --- */

static const struct dl_res *dl_uav_of(struct dl_cv *v, const struct dl_opnd *o)
{
   if (o->type != DLO_UAV || o->idx[0] >= DL_MAX_UAV || !v->uav[o->idx[0]].used)
   {
      dl_fail(&v->d, "a buffer or an image that was not declared");
      return NULL;
   }
   return &v->uav[o->idx[0]];
}

/* The word of workgroup memory @g a byte address and a word after it
 * name. */
static uint32_t dl_tgsm_ptr(struct dl_cv *v, const struct dl_opnd *g, uint32_t byte, unsigned word)
{
   struct dl_mod *d = &v->d;
   uint32_t at;
   if (g->idx[0] >= DL_MAX_TGSM || !v->tgsm[g->idx[0]].words)
   {
      dl_fail(d, "workgroup memory that was not declared");
      return dl_undef(d, d->t_i32);
   }
   at = dl_binop(d, DL_LSHR, byte, dl_ci(d, 2));
   if (word)
      at = dl_binop(d, DL_ADD, at, dl_ci(d, (int32_t)word));
   return dl_gep(d, dl_type(d, DL_T_ARRAY, v->tgsm[g->idx[0]].words, d->t_i32, NULL, NULL),
         v->tgsm[g->idx[0]].ref, at);
}

/* Where in a buffer or an image written to: a raw buffer's byte, a
 * typed one's element, an image's texel and slice. */
static void dl_uav_coords(struct dl_cv *v, const struct dl_res *u, const struct dl_opnd *addr,
      uint32_t c[3])
{
   unsigned i, nc = u->dim == 11 || u->dim == 1 ? 1 : dl_dim_coords(u->dim);
   for (i = 0; i < 3; i++)
      c[i] = i < nc ? dl_src(v, addr, i, false) : dl_undef(&v->d, v->d.t_i32);
}

/* ld_uav_typed: dst, where, the image or buffer */
static void dl_ld_uav_typed(struct dl_cv *v, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   const struct dl_res *u = dl_uav_of(v, &o[2]);
   struct dl_args a;
   uint32_t c[3], ret, x[4];
   unsigned i;
   bool flt;
   if (!u)
      return;
   flt = u->ret == 0;
   v->typed_uav_loads = true;
   dl_uav_coords(v, u, &o[1], c);
   a.n = 0;
   if (u->dim == 1)
   {
      dl_arg(&a, d->t_i32, dl_ci(d, 68));
      dl_arg(&a, d->t_handle, u->handle);
      dl_arg(&a, d->t_i32, c[0]);
      dl_arg(&a, d->t_i32, dl_undef(d, d->t_i32));
      ret = dl_call(d, flt ? "dx.op.bufferLoad.f32" : "dx.op.bufferLoad.i32",
            flt ? d->t_resret_f : d->t_resret_i, &a, 3);
   }
   else
   {
      dl_arg(&a, d->t_i32, dl_ci(d, 66));
      dl_arg(&a, d->t_handle, u->handle);
      dl_arg(&a, d->t_i32, dl_undef(d, d->t_i32));
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_i32, c[i]);
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_i32, dl_undef(d, d->t_i32));
      ret = dl_call(d, flt ? "dx.op.textureLoad.f32" : "dx.op.textureLoad.i32",
            flt ? d->t_resret_f : d->t_resret_i, &a, 3);
   }
   for (i = 0; i < 4; i++)
      if ((o[0].mask >> i) & 1)
         x[i] = dl_extract(d, ret, dl_src_comp(&o[2], i));
   dl_write4(v, &o[0], x, flt);
}

/* store_uav_typed: the image or buffer, where, the value; every
 * component is written, as Direct3D has it */
static void dl_store_uav_typed(struct dl_cv *v, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   const struct dl_res *u = dl_uav_of(v, &o[0]);
   struct dl_args a;
   uint32_t c[3];
   unsigned i;
   bool flt;
   if (!u)
      return;
   flt = u->ret == 0;
   dl_uav_coords(v, u, &o[1], c);
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, u->dim == 1 ? 69 : 67));
   dl_arg(&a, d->t_handle, u->handle);
   if (u->dim == 1)
   {
      dl_arg(&a, d->t_i32, c[0]);
      dl_arg(&a, d->t_i32, dl_undef(d, d->t_i32));
   }
   else
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_i32, c[i]);
   for (i = 0; i < 4; i++)
      dl_arg(&a, flt ? d->t_float : d->t_i32, dl_src(v, &o[2], i, flt));
   dl_arg(&a, d->t_i8, dl_ci8(d, 15));
   if (u->dim == 1)
      dl_call(d, flt ? "dx.op.bufferStore.f32" : "dx.op.bufferStore.i32", d->t_void, &a, 1);
   else
      dl_call(d, flt ? "dx.op.textureStore.f32" : "dx.op.textureStore.i32", d->t_void, &a, 1);
}

/* ld_raw from a buffer written to or from workgroup memory: dst, the
 * byte, where from; the source's swizzle picks the words */
static void dl_ld_raw_uav(struct dl_cv *v, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   uint32_t x[4], ret = DL_NONE, byte = dl_src(v, &o[1], 0, false);
   unsigned i;
   if (o[2].type == DLO_UAV)
   {
      const struct dl_res *u = dl_uav_of(v, &o[2]);
      struct dl_args a;
      if (!u)
         return;
      a.n = 0;
      dl_arg(&a, d->t_i32, dl_ci(d, 68));
      dl_arg(&a, d->t_handle, u->handle);
      dl_arg(&a, d->t_i32, byte);
      dl_arg(&a, d->t_i32, dl_undef(d, d->t_i32));
      ret = dl_call(d, "dx.op.bufferLoad.i32", d->t_resret_i, &a, 3);
      /* any load from a buffer written to counts as one */
      v->typed_uav_loads = true;
   }
   for (i = 0; i < 4; i++)
   {
      if (!((o[0].mask >> i) & 1))
         continue;
      if (ret != DL_NONE)
         x[i] = dl_extract(d, ret, dl_src_comp(&o[2], i));
      else
         x[i] = dl_load(d, dl_tgsm_ptr(v, &o[2], byte, dl_src_comp(&o[2], i)), d->t_i32);
   }
   dl_write4(v, &o[0], x, false);
}

/* store_raw: where to (its mask the words), the byte, the value */
static void dl_store_raw(struct dl_cv *v, const struct dl_opnd *o)
{
   struct dl_mod *d = &v->d;
   uint32_t byte = dl_src(v, &o[1], 0, false);
   unsigned i;
   if (o[0].type == DLO_UAV)
   {
      const struct dl_res *u = dl_uav_of(v, &o[0]);
      struct dl_args a;
      unsigned mask = o[0].mask ? o[0].mask : 1;
      if (!u)
         return;
      if (mask != 1 && mask != 3 && mask != 7 && mask != 15)
      {
         dl_fail(d, "words of a raw buffer written that do not follow one another");
         return;
      }
      a.n = 0;
      dl_arg(&a, d->t_i32, dl_ci(d, 69));
      dl_arg(&a, d->t_handle, u->handle);
      dl_arg(&a, d->t_i32, byte);
      dl_arg(&a, d->t_i32, dl_undef(d, d->t_i32));
      for (i = 0; i < 4; i++)
         dl_arg(&a, d->t_i32, ((mask >> i) & 1) ? dl_src(v, &o[2], i, false)
               : dl_undef(d, d->t_i32));
      dl_arg(&a, d->t_i8, dl_ci8(d, (int32_t)mask));
      dl_call(d, "dx.op.bufferStore.i32", d->t_void, &a, 1);
      return;
   }
   if (o[0].type != DLO_TGSM)
   {
      dl_fail(d, "a raw store to what is neither a buffer nor workgroup memory");
      return;
   }
   for (i = 0; i < 4; i++)
      if ((o[0].mask >> i) & 1)
         dl_store(d, dl_tgsm_ptr(v, &o[0], byte, i), dl_src(v, &o[2], i, false));
}

/* An atomic operation: the operation's place among add, and, or, xor,
 * imin, imax, umin, umax, exchange, as DXIL numbers them; @op is the
 * instruction.  Returns the old value. */
static uint32_t dl_atomic(struct dl_cv *v, unsigned op, const struct dl_opnd *dst,
      const struct dl_opnd *addr, const struct dl_opnd *cmp, const struct dl_opnd *val)
{
   /* DXIL's and LLVM's numbers of an operation, by the bytecode's */
   static const uint8_t dx_of[21] = {
      1, 2, 3, 0, 0, 5, 4, 7, 6, 0, 0, 0, 1, 2, 3, 8, 0, 5, 4, 7, 6
   };
   static const uint8_t llvm_of[21] = {
      3, 5, 6, 0, 1, 7, 8, 9, 10, 0, 0, 1, 3, 5, 6, 0, 0, 7, 8, 9, 10
   };
   struct dl_mod *d = &v->d;
   unsigned k = op - 169;
   uint32_t x = dl_src(v, val, 0, false);
   if (k > 20)
      return dl_undef(d, d->t_i32);
   if (dst->type == DLO_UAV)
   {
      const struct dl_res *u = dl_uav_of(v, dst);
      struct dl_args a;
      uint32_t c[3];
      unsigned i;
      if (!u)
         return dl_undef(d, d->t_i32);
      dl_uav_coords(v, u, addr, c);
      a.n = 0;
      dl_arg(&a, d->t_i32, dl_ci(d, cmp ? 79 : 78));
      dl_arg(&a, d->t_handle, u->handle);
      if (!cmp)
         dl_arg(&a, d->t_i32, dl_ci(d, dx_of[k]));
      for (i = 0; i < 3; i++)
         dl_arg(&a, d->t_i32, c[i]);
      if (cmp)
         dl_arg(&a, d->t_i32, dl_src(v, cmp, 0, false));
      dl_arg(&a, d->t_i32, x);
      return dl_call(d, cmp ? "dx.op.atomicCompareExchange.i32" : "dx.op.atomicBinOp.i32",
            d->t_i32, &a, 1);
   }
   if (dst->type == DLO_TGSM)
   {
      uint32_t ptr = dl_tgsm_ptr(v, dst, dl_src(v, addr, 0, false), 0);
      if (cmp)
         return dl_extract(d, dl_cmpxchg(d, ptr, dl_src(v, cmp, 0, false), x), 0);
      return dl_atomicrmw(d, llvm_of[k], ptr, x);
   }
   dl_fail(d, "an atomic on what is neither a buffer nor workgroup memory");
   return dl_undef(d, d->t_i32);
}

/* sync: the bytecode's flags (threads, workgroup memory, a workgroup's
 * view of buffers, the device's) as DXIL's barrier mode */
static void dl_sync(struct dl_cv *v, uint32_t tok)
{
   struct dl_mod *d = &v->d;
   struct dl_args a;
   unsigned mode = 0;
   if (tok & (1u << 11))
      mode |= 1;
   if (tok & (1u << 12))
      mode |= 8;
   if (tok & (1u << 13))
      mode |= 4;
   if (tok & (1u << 14))
      mode |= 2;
   if (!mode)
      return;
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, 80));
   dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)mode));
   dl_call(d, "dx.op.barrier", d->t_void, &a, 4);
}

/* A geometry stage's emit, cut or both, on a stream */
static void dl_stream_op(struct dl_cv *v, unsigned code, unsigned stream)
{
   struct dl_mod *d = &v->d;
   struct dl_args a;
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)code));
   dl_arg(&a, d->t_i8, dl_ci8(d, (int32_t)stream));
   dl_call(d, code == 97 ? "dx.op.emitStream" : code == 98 ? "dx.op.cutStream"
         : "dx.op.emitThenCutStream", d->t_void, &a, 1);
}

static void dl_convert(struct dl_cv *v, const struct dl_ins *in)
{
   struct dl_mod *d = &v->d;
   const struct dl_opnd *o = in->o;
   struct dl_desc x;
   struct dl_nest *n;
   uint32_t r[4], s[3];
   unsigned c, i;

   /* what cannot be reached is not written, but its nesting is followed */
   if (v->dead)
   {
      switch (in->op)
      {
         case 31: case 48: case 76:
            if (v->nnest >= DL_MAX_NEST)
            {
               dl_fail(d, "nesting too deep");
               return;
            }
            memset(&v->nest[v->nnest], 0, sizeof(v->nest[0]));
            v->nest[v->nnest].kind = in->op == 31 ? 0 : in->op == 48 ? 1 : 2;
            v->nest[v->nnest].dead = 1;
            v->nnest++;
            return;
         case 18: case 21: case 22: case 23: case 6: case 10:
            break;
         default:
            return;
      }
   }
   v->sat = (in->tok & (1u << 13)) != 0 && in->op != 61;

   if (dl_simple(in->op, &x))
   {
      for (c = 0; c < 4; c++)
      {
         if (!((o[0].mask >> c) & 1))
            continue;
         for (i = 0; i < x.nsrc; i++)
            s[i] = dl_src(v, &o[1 + i], c, x.sflt);
         r[c] = dl_simple_one(v, &x, s);
      }
      dl_write4(v, &o[0], r, x.dflt);
      return;
   }

   switch (in->op)
   {
      case 54:   /* mov */
      {
         bool f[4];
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
            {
               /* a sign or a magnitude taken on the way is a float's */
               f[c] = v->sat || o[1].mod || dl_prefers_float(v, &o[0], c);
               r[c] = dl_src(v, &o[1], c, f[c]);
            }
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
               dl_dst(v, &o[0], c, r[c], f[c]);
         break;
      }
      case 55:   /* movc */
      {
         bool f[4];
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
            {
               uint32_t cond = dl_nonzero(v, dl_src(v, &o[1], c, false));
               f[c] = v->sat || o[2].mod || o[3].mod || dl_prefers_float(v, &o[0], c);
               r[c] = dl_select(d, cond, dl_src(v, &o[2], c, f[c]), dl_src(v, &o[3], c, f[c]));
            }
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
               dl_dst(v, &o[0], c, r[c], f[c]);
         break;
      }
      case 15: case 16: case 17:   /* dp2 dp3 dp4 */
      {
         static const char *const names[3] = { "dx.op.dot2.f32", "dx.op.dot3.f32", "dx.op.dot4.f32" };
         unsigned nc = in->op - 13;
         struct dl_args a;
         a.n = 0;
         dl_arg(&a, d->t_i32, dl_ci(d, 54 + (int32_t)(in->op - 15)));
         for (i = 0; i < nc; i++)
            dl_arg(&a, d->t_float, dl_src(v, &o[1], i, true));
         for (i = 0; i < nc; i++)
            dl_arg(&a, d->t_float, dl_src(v, &o[2], i, true));
         r[0] = r[1] = r[2] = r[3] = dl_call(d, names[in->op - 15], d->t_float, &a, 2);
         dl_write4(v, &o[0], r, true);
         break;
      }
      case 77:   /* sincos */
      {
         uint32_t sn[4], cs[4];
         for (c = 0; c < 4; c++)
         {
            if ((o[0].mask >> c) & 1)
               sn[c] = dl_unary_f(v, 13, dl_src(v, &o[2], c, true));
            if ((o[1].mask >> c) & 1)
               cs[c] = dl_unary_f(v, 12, dl_src(v, &o[2], c, true));
         }
         dl_write4(v, &o[0], sn, true);
         dl_write4(v, &o[1], cs, true);
         break;
      }
      case 78: case 81: case 38:   /* udiv: quotient, remainder; umul, imul: high word, low word */
      case 132: case 133:          /* uaddc, usubb: the result, the carry or the borrow */
      {
         /* the calls of that name, which divide by zero as the bytecode
          * does where LLVM's own division does not say */
         bool carry = in->op >= 132;
         unsigned code = in->op == 78 ? 43 : in->op == 81 ? 42 : in->op == 38 ? 41 : in->op == 132 ? 44 : 45;
         uint32_t first[4], second[4];
         for (c = 0; c < 4; c++)
         {
            struct dl_args a;
            uint32_t both;
            bool want0 = o[0].type != DLO_NULL && ((o[0].mask >> c) & 1);
            bool want1 = o[1].type != DLO_NULL && ((o[1].mask >> c) & 1);
            if (!want0 && !want1)
               continue;
            if (in->op == 38 && !want0)
            {
               /* the low word alone is a plain product */
               second[c] = dl_binop(d, DL_MUL, dl_src(v, &o[2], c, false), dl_src(v, &o[3], c, false));
               continue;
            }
            a.n = 0;
            dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)code));
            dl_arg(&a, d->t_i32, dl_src(v, &o[2], c, false));
            dl_arg(&a, d->t_i32, dl_src(v, &o[3], c, false));
            both = dl_call(d, carry ? "dx.op.binaryWithCarryOrBorrow.i32" : "dx.op.binaryWithTwoOuts.i32",
                  carry ? d->t_i32c : d->t_twoi32, &a, 2);
            if (want0)
               first[c] = dl_extract(d, both, 0);
            if (want1)
            {
               second[c] = dl_extract(d, both, 1);
               if (carry)
                  second[c] = dl_cast(d, DL_ZEXT, second[c], d->t_i32);
            }
         }
         if (o[0].type != DLO_NULL)
            dl_write4(v, &o[0], first, false);
         if (o[1].type != DLO_NULL)
            dl_write4(v, &o[1], second, false);
         break;
      }
      case 140:  /* bfi: width, offset, what to put in, what to put it in */
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
            {
               struct dl_args a;
               a.n = 0;
               dl_arg(&a, d->t_i32, dl_ci(d, 53));
               for (i = 0; i < 4; i++)
                  dl_arg(&a, d->t_i32, dl_src(v, &o[1 + i], c, false));
               r[c] = dl_call(d, "dx.op.quaternary.i32", d->t_i32, &a, 2);
            }
         dl_write4(v, &o[0], r, false);
         break;
      case 13:   /* discard */
      {
         struct dl_args a;
         a.n = 0;
         dl_arg(&a, d->t_i32, dl_ci(d, 82));
         dl_arg(&a, d->t_i1, dl_test(v, in->tok, &o[0]));
         dl_call(d, "dx.op.discard", d->t_void, &a, 1);
         break;
      }
      case 69: case 70: case 71: case 72: case 73: case 74:
         dl_sample(v, in->op, o, in->offs, in->has_offs);
         break;
      case 45: case 46: case 165:
         if (in->op == 165 && (o[2].type == DLO_UAV || o[2].type == DLO_TGSM))
            dl_ld_raw_uav(v, o);
         else
            dl_load_texel(v, in->op, o);
         break;
      case 61: case 121:
         dl_dimensions(v, in->op, in->tok, o);
         break;
      case 109:
         dl_gather(v, o, in->offs, in->has_offs);
         break;
      case 111:  /* sampleinfo: how many samples a texel of the texture has */
      {
         const struct dl_res *t = dl_tex_of(v, &o[1]);
         struct dl_args a;
         uint32_t count, zero;
         bool as_uint = (in->tok & (1u << 11)) != 0;
         if (!t)
            break;
         a.n = 0;
         dl_arg(&a, d->t_i32, dl_ci(d, 72));
         dl_arg(&a, d->t_handle, t->handle);
         dl_arg(&a, d->t_i32, dl_ci(d, 0));
         count = dl_extract(d, dl_call(d, "dx.op.getDimensions", d->t_dims, &a, 3), 3);
         if (!as_uint)
            count = dl_cast(d, DL_UITOFP, count, d->t_float);
         zero = as_uint ? dl_ci(d, 0) : dl_cf(d, 0);
         for (c = 0; c < 4; c++)
            r[c] = dl_src_comp(&o[1], c) == 0 ? count : zero;
         dl_write4(v, &o[0], r, !as_uint);
         break;
      }
      case 108:
         dl_lod(v, o);
         break;

      /* --- control flow --- */
      case 31:   /* if */
      {
         uint32_t cond, yes;
         if (v->nnest >= DL_MAX_NEST)
         {
            dl_fail(d, "nesting too deep");
            break;
         }
         cond = dl_test(v, in->tok, &o[0]);
         n    = &v->nest[v->nnest++];
         memset(n, 0, sizeof(*n));
         yes    = dl_label_new(d);
         n->a   = dl_label_new(d);
         n->end = dl_label_new(d);
         dl_condbr(d, cond, yes, n->a);
         dl_label_place(d, yes);
         break;
      }
      case 18:   /* else */
         if (!v->nnest || v->nest[v->nnest - 1].kind != 0)
         {
            dl_fail(d, "an else with no if");
            break;
         }
         n = &v->nest[v->nnest - 1];
         if (n->dead)
            break;
         if (!d->terminated)
            dl_br(d, n->end);
         dl_label_place(d, n->a);
         n->ncase = 1;
         v->dead  = false;
         break;
      case 21:   /* endif */
         if (!v->nnest || v->nest[v->nnest - 1].kind != 0)
         {
            dl_fail(d, "an endif with no if");
            break;
         }
         n = &v->nest[--v->nnest];
         if (n->dead)
            break;
         if (!n->ncase)
         {
            if (!d->terminated)
               dl_br(d, n->end);
            dl_label_place(d, n->a);
         }
         dl_label_place(d, n->end);
         v->dead = false;
         break;
      case 48:   /* loop */
         if (v->nnest >= DL_MAX_NEST)
         {
            dl_fail(d, "nesting too deep");
            break;
         }
         n = &v->nest[v->nnest++];
         memset(n, 0, sizeof(*n));
         n->kind = 1;
         n->a    = dl_label_new(d);
         n->end  = dl_label_new(d);
         dl_label_place(d, n->a);
         break;
      case 22:   /* endloop */
         if (!v->nnest || v->nest[v->nnest - 1].kind != 1)
         {
            dl_fail(d, "an endloop with no loop");
            break;
         }
         n = &v->nest[--v->nnest];
         if (n->dead)
            break;
         if (!d->terminated)
            dl_br(d, n->a);
         dl_label_place(d, n->end);
         v->dead = false;
         break;
      case 2:    /* break */
         if ((n = dl_nest_for(v, false)) != NULL)
         {
            dl_br(d, n->end);
            v->dead = true;
         }
         break;
      case 7:    /* continue */
         if ((n = dl_nest_for(v, true)) != NULL)
         {
            dl_br(d, n->a);
            v->dead = true;
         }
         break;
      case 3: case 8:   /* breakc, continuec */
         if ((n = dl_nest_for(v, in->op == 8)) != NULL)
         {
            uint32_t on = dl_label_new(d);
            dl_condbr(d, dl_test(v, in->tok, &o[0]), in->op == 8 ? n->a : n->end, on);
            dl_label_place(d, on);
         }
         break;
      case 62:   /* ret */
         dl_inst(d, DL_I_RET, 0, 0, NULL, 0, false);
         v->dead = true;
         break;
      case 63:   /* retc */
      {
         uint32_t out = dl_label_new(d);
         uint32_t on  = dl_label_new(d);
         dl_condbr(d, dl_test(v, in->tok, &o[0]), out, on);
         dl_label_place(d, out);
         dl_inst(d, DL_I_RET, 0, 0, NULL, 0, false);
         dl_label_place(d, on);
         break;
      }
      case 76:   /* switch */
      {
         /* its cases are ahead: read on to its end for them */
         const uint32_t *p = in->next;
         struct rslc_pbuf sw;
         uint32_t cond, deflt;
         unsigned depth = 0;

         if (v->nnest >= DL_MAX_NEST)
         {
            dl_fail(d, "nesting too deep");
            break;
         }
         memset(&sw, 0, sizeof(sw));
         if (!rslc_pbuf_init(d->c, &sw, 0, 64))
         {
            d->failed = true;
            break;
         }
         cond = dl_src(v, &o[0], 0, false);
         n    = &v->nest[v->nnest++];
         memset(n, 0, sizeof(*n));
         n->kind  = 2;
         n->cases = DL_COUNT(v->case_labels, uint32_t);
         n->end   = dl_label_new(d);
         n->a     = DL_NONE;
         deflt    = DL_NONE;
         dl_put(d, &sw, &cond, 4);
         dl_put(d, &sw, &deflt, 4);
         while (p < v->prog_end && !d->failed)
         {
            unsigned op  = *p & 0x7FF;
            uint32_t len = op == 53 ? (p + 1 < v->prog_end ? p[1] : 0) : (*p >> 24) & 0x7F;
            if (!len || p + len > v->prog_end)
            {
               dl_fail(d, "a program that ends inside a switch");
               break;
            }
            if (op == 76)
               depth++;
            else if (op == 23)
            {
               if (!depth)
                  break;
               depth--;
            }
            else if (!depth && op == 6 && len >= 3)
            {
               uint32_t label = dl_label_new(d);
               uint32_t value = dl_ci(d, (int32_t)p[2]);
               dl_put(d, &v->case_labels, &label, 4);
               dl_put(d, &sw, &value, 4);
               dl_put(d, &sw, &label, 4);
            }
            else if (!depth && op == 10)
               n->a = dl_label_new(d);
            p += len;
         }
         if (!d->failed)
         {
            deflt = n->a == DL_NONE ? n->end : n->a;
            memcpy(sw.data + 4, &deflt, 4);
            dl_inst(d, DL_I_SWITCH, 0, 0, (const uint32_t*)(const void*)sw.data,
                  (unsigned)(sw.len / 4), false);
         }
         rslc_pbuf_free(d->c, &sw);
         v->dead = true;
         break;
      }
      case 6: case 10: case 23:   /* case, default, endswitch */
         if (!v->nnest || v->nest[v->nnest - 1].kind != 2)
         {
            dl_fail(d, "a case with no switch");
            break;
         }
         n = &v->nest[v->nnest - 1];
         if (in->op == 23)
            v->nnest--;
         if (n->dead)
            break;
         if (in->op == 6)
            dl_label_place(d, *DL_AT(v->case_labels, uint32_t, n->cases + n->ncase++));
         else if (in->op == 10)
            dl_label_place(d, n->a);
         else
            dl_label_place(d, n->end);
         v->dead = false;
         break;
      case 58:   /* nop */
      case 53:   /* data that is not code */
         break;
      case 163:  /* ld_uav_typed */
         dl_ld_uav_typed(v, o);
         break;
      case 164:  /* store_uav_typed */
         dl_store_uav_typed(v, o);
         break;
      case 166:  /* store_raw */
         dl_store_raw(v, o);
         break;
      case 169: case 170: case 171: case 173: case 174: case 175: case 176: case 177:
         dl_atomic(v, in->op, &o[0], &o[1], NULL, &o[2]);
         break;
      case 172:  /* atomic_cmp_store */
         dl_atomic(v, in->op, &o[0], &o[1], &o[2], &o[3]);
         break;
      case 180: case 181: case 182: case 183: case 184: case 186: case 187: case 188: case 189:
         r[0] = dl_atomic(v, in->op, &o[1], &o[2], NULL, &o[3]);
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
               dl_dst(v, &o[0], c, r[0], false);
         break;
      case 185:  /* imm_atomic_cmp_exch */
         r[0] = dl_atomic(v, in->op, &o[1], &o[2], &o[3], &o[4]);
         for (c = 0; c < 4; c++)
            if ((o[0].mask >> c) & 1)
               dl_dst(v, &o[0], c, r[0], false);
         break;
      case 190:  /* sync */
         dl_sync(v, in->tok);
         break;
      case 19:   /* emit */
         dl_stream_op(v, 97, 0);
         break;
      case 9:    /* cut */
         dl_stream_op(v, 98, 0);
         break;
      case 20:   /* emitthencut */
         dl_stream_op(v, 99, 0);
         break;
      case 117: case 118:   /* emit_stream, cut_stream */
         dl_stream_op(v, in->op == 117 ? 97 : 98, o[0].idx[0]);
         break;
      default:
         dl_fail(d, "an instruction this does not know");
         break;
   }
}

/* ------------------------------------------------------------------ */
/* The stage                                                           */
/* ------------------------------------------------------------------ */

static uint32_t dl_u32(const uint8_t *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const uint8_t *dl_chunk(const uint8_t *dxbc, size_t len, const char *tag, const char *tag2,
      uint32_t *size)
{
   uint32_t i, n;
   if (len < 32 || memcmp(dxbc, "DXBC", 4))
      return NULL;
   n = dl_u32(dxbc + 28);
   for (i = 0; i < n && 32 + 4 * (size_t)i + 4 <= len; i++)
   {
      uint32_t off = dl_u32(dxbc + 32 + 4 * i);
      if ((size_t)off + 8 > len)
         return NULL;
      if (!memcmp(dxbc + off, tag, 4) || (tag2 && !memcmp(dxbc + off, tag2, 4)))
      {
         *size = dl_u32(dxbc + off + 4);
         if ((size_t)off + 8 + *size > len)
            return NULL;
         return dxbc + off + 8;
      }
   }
   return NULL;
}

static bool dl_read_sig(struct dl_cv *v, const uint8_t *chunk, uint32_t size, struct dl_sig *sig,
      unsigned *count, bool streams)
{
   uint32_t i, n, es = streams ? 28 : 24;
   if (!chunk || size < 8)
      return false;
   n = dl_u32(chunk);
   if (n > DL_MAX_SIG || 8 + es * (size_t)n > size)
   {
      dl_fail(&v->d, "a signature this cannot hold");
      return false;
   }
   for (i = 0; i < n; i++)
   {
      const uint8_t *e = chunk + 8 + es * i;
      uint32_t name;
      /* a stream's element says its stream first */
      sig[i].stream = streams ? (uint8_t)dl_u32(e) : 0;
      if (streams)
         e += 4;
      name = dl_u32(e);
      if (name >= size || !memchr(chunk + name, 0, size - name))
         return false;
      sig[i].name     = (const char*)chunk + name;
      sig[i].index    = dl_u32(e + 4);
      sig[i].sysval   = dl_u32(e + 8);
      sig[i].comptype = dl_u32(e + 12);
      sig[i].reg      = dl_u32(e + 16);
      sig[i].mask     = e[20];
      sig[i].rw       = e[21];
      sig[i].interp   = 0;
   }
   *count = n;
   return true;
}

/* The declarations: counted the first time through, kept the second. */
static void dl_declare(struct dl_cv *v, const struct dl_ins *in, const uint32_t *p, bool keep)
{
   struct dl_opnd o;
   const uint32_t *q;
   unsigned i;

   switch (in->op)
   {
      case 106:   /* dcl_globalFlags: bit 11 is refactoring allowed */
         v->precise = !(in->tok & (1u << 11));
         break;
      case 155:   /* dcl_thread_group: the workgroup's size */
         if (p + 3 < in->next)
         {
            v->threads[0] = p[1];
            v->threads[1] = p[2];
            v->threads[2] = p[3];
         }
         break;
      case 92:    /* dcl_output_topology */
         v->gs_topology = (in->tok >> 11) & 0x3F;
         break;
      case 93:    /* dcl_input_primitive */
         v->gs_in = (in->tok >> 11) & 0x3F;
         break;
      case 94:    /* dcl_maxout */
         if (p + 1 < in->next)
            v->gs_max = p[1];
         break;
      case 206:   /* dcl_gsinstances */
         if (p + 1 < in->next)
            v->gs_instances = p[1];
         break;
      case 143:   /* dcl_stream */
         dl_read_opnd(v, p + 1, in->next, &o);
         if (o.idx[0] < 4)
            v->gs_streams |= 1u << o.idx[0];
         break;
      case 95:    /* dcl_input: a geometry stage's primitive id is in its signature */
         dl_read_opnd(v, p + 1, in->next, &o);
         if (keep && o.type == DLO_PRIMID && v->stage == 2)
         {
            if (v->nisig >= DL_MAX_SIG)
            {
               dl_fail(&v->d, "a signature this cannot hold");
               break;
            }
            v->isig[v->nisig].name     = "SV_PrimitiveID";
            v->isig[v->nisig].index    = 0;
            v->isig[v->nisig].sysval   = 7;
            v->isig[v->nisig].comptype = 1;
            v->isig[v->nisig].reg      = 0xFFFFFFFFu;
            v->isig[v->nisig].mask     = 1;
            v->isig[v->nisig].rw       = 1;
            v->isig[v->nisig].interp   = 0;
            v->isig[v->nisig].stream   = 0;
            v->nisig++;
         }
         break;
      case 156:   /* dcl_uav_typed */
      case 157:   /* dcl_uav_raw */
         q = dl_read_opnd(v, p + 1, in->next, &o);
         if (!keep)
            break;
         if (o.idx[0] >= DL_MAX_UAV)
         {
            dl_fail(&v->d, "more images and buffers written to than this holds");
            break;
         }
         v->uav[o.idx[0]].used = 1;
         v->uav[o.idx[0]].glc  = (uint8_t)((in->tok >> 16) & 1);
         if (in->op == 157)
         {
            v->uav[o.idx[0]].dim = 11;
            v->uav[o.idx[0]].ret = 2;
            v->raw_buffers       = true;
         }
         else
         {
            /* the first component's type: 1 unorm, 2 snorm, 3 int, 4 uint, 5 float */
            unsigned ret = q < in->next ? *q & 0xF : 5;
            v->uav[o.idx[0]].dim  = (uint8_t)((in->tok >> 11) & 0x1F);
            v->uav[o.idx[0]].ret  = ret == 3 ? 1 : ret == 4 ? 2 : 0;
            v->uav[o.idx[0]].norm = (uint8_t)(ret == 1 ? 1 : ret == 2 ? 2 : 0);
         }
         break;
      case 159:   /* dcl_tgsm_raw: which, how many bytes */
         q = dl_read_opnd(v, p + 1, in->next, &o);
         if (!keep)
            break;
         if (o.idx[0] >= DL_MAX_TGSM || q >= in->next)
         {
            dl_fail(&v->d, "more workgroup memory than this holds");
            break;
         }
         v->tgsm[o.idx[0]].words = (*q + 3) / 4;
         break;
      case 158: case 160: case 162:
         dl_fail(&v->d, "a structured buffer");
         break;
      case 104:   /* dcl_temps */
         if (p + 1 < in->next)
            v->ntemps = p[1];
         break;
      case 105:   /* dcl_indexable_temp: which, how many registers, how many components */
         if (p + 3 < in->next)
         {
            if (!keep)
            {
               if (p[1] + 1 > v->nxtemps)
                  v->nxtemps = p[1] + 1;
            }
            else if (p[1] < v->nxtemps)
            {
               v->xtemps[p[1]].size  = p[2];
               v->xtemps[p[1]].comps = p[3];
            }
         }
         break;
      case 88:    /* dcl_resource */
      case 161:   /* dcl_resource_raw */
         q = dl_read_opnd(v, p + 1, in->next, &o);
         if (!keep)
            break;
         if (o.idx[0] >= DL_MAX_TEX)
         {
            dl_fail(&v->d, "more textures than this holds");
            break;
         }
         v->tex[o.idx[0]].used = 1;
         if (in->op == 161)
         {
            v->tex[o.idx[0]].dim = 11;
            v->tex[o.idx[0]].ret = 2;
            v->raw_buffers       = true;
         }
         else
         {
            unsigned ret = q < in->next ? *q & 0xF : 5;
            v->tex[o.idx[0]].dim = (uint8_t)((in->tok >> 11) & 0x1F);
            v->tex[o.idx[0]].ret = ret == 3 ? 1 : ret == 4 ? 2 : 0;
         }
         break;
      case 90:    /* dcl_sampler */
         dl_read_opnd(v, p + 1, in->next, &o);
         if (!keep)
            break;
         if (o.idx[0] >= DL_MAX_SMP)
         {
            dl_fail(&v->d, "more samplers than this holds");
            break;
         }
         v->smp[o.idx[0]].used = 1;
         v->smp[o.idx[0]].cmp  = ((in->tok >> 11) & 0xF) == 1;
         break;
      case 89:    /* dcl_constantbuffer */
         dl_read_opnd(v, p + 1, in->next, &o);
         if (!keep)
            break;
         if (o.idx[0] >= DL_MAX_CB)
         {
            dl_fail(&v->d, "more constant buffers than this holds");
            break;
         }
         v->cb[o.idx[0]].used = 1;
         v->cb[o.idx[0]].size = o.idx[1];
         break;
      case 98: case 99: case 100:   /* a fragment stage's input: how it is interpolated */
         dl_read_opnd(v, p + 1, in->next, &o);
         if (!keep)
            break;
         for (i = 0; i < v->nisig; i++)
            if (v->isig[i].reg == o.idx[0] && (v->isig[i].mask & o.mask))
               v->isig[i].interp = (uint8_t)((in->tok >> 11) & 0xF);
         break;
      default:
         break;
   }
}

static bool dl_is_decl(unsigned op)
{
   return DL_IS_DECL(op);
}

/* Which temporaries the program has in use, and what as. */
static void dl_survey(struct dl_cv *v, const struct dl_ins *in)
{
   struct dl_desc x;
   unsigned i, c;

   for (i = 0; i < in->nops; i++)
   {
      const struct dl_opnd *o = &in->o[i];
      unsigned k;
      if (o->type == DLO_TEMP && o->idx[0] < v->ntemps)
         for (c = 0; c < 4; c++)
            v->slots[o->idx[0] * 4 + c].used = 1;
      for (k = 0; k < o->ndim; k++)
         if (o->rel[k] && o->rel_reg[k] < v->ntemps)
            for (c = 0; c < 4; c++)
               v->slots[o->rel_reg[k] * 4 + c].used = 1;
   }
   if (dl_simple(in->op, &x))
   {
      dl_vote(v, &in->o[0], true, x.dflt ? 1 : -1);
      for (i = 0; i < x.nsrc; i++)
         dl_vote(v, &in->o[1 + i], false, x.sflt ? 1 : -1);
      return;
   }
   switch (in->op)
   {
      case 15: case 16: case 17:
         dl_vote(v, &in->o[0], true, 1);
         dl_vote(v, &in->o[1], false, 1);
         dl_vote(v, &in->o[2], false, 1);
         break;
      case 77:
         dl_vote(v, &in->o[0], true, 1);
         dl_vote(v, &in->o[1], true, 1);
         dl_vote(v, &in->o[2], false, 1);
         break;
      case 69: case 70: case 71: case 72: case 73: case 74: case 109: case 108:
         dl_vote(v, &in->o[0], true, 1);
         dl_vote(v, &in->o[1], false, 1);
         break;
      case 45: case 46: case 165:
         dl_vote(v, &in->o[1], false, -1);
         if (in->op == 165 && (in->o[2].type == DLO_UAV || in->o[2].type == DLO_TGSM))
            dl_vote(v, &in->o[0], true, -1);
         break;
      case 163:
      {
         /* typed: as the image's values are */
         const struct dl_opnd *u = &in->o[2];
         int f = u->idx[0] < DL_MAX_UAV && v->uav[u->idx[0]].ret == 0 ? 1 : -1;
         dl_vote(v, &in->o[0], true, f);
         dl_vote(v, &in->o[1], false, -1);
         break;
      }
      case 164:
      {
         const struct dl_opnd *u = &in->o[0];
         int f = u->idx[0] < DL_MAX_UAV && v->uav[u->idx[0]].ret == 0 ? 1 : -1;
         dl_vote(v, &in->o[1], false, -1);
         dl_vote(v, &in->o[2], false, f);
         break;
      }
      case 166:
         dl_vote(v, &in->o[1], false, -1);
         dl_vote(v, &in->o[2], false, -1);
         break;
      case 169: case 170: case 171: case 172: case 173: case 174: case 175: case 176: case 177:
      case 180: case 181: case 182: case 183: case 184: case 185: case 186: case 187: case 188:
      case 189:
         for (i = 0; i < in->nops; i++)
            dl_vote(v, &in->o[i], i == 0, -1);
         break;
      case 78: case 81: case 38: case 132: case 133:
         dl_vote(v, &in->o[0], true, -1);
         dl_vote(v, &in->o[1], true, -1);
         dl_vote(v, &in->o[2], false, -1);
         dl_vote(v, &in->o[3], false, -1);
         break;
      default:
         break;
   }
}

static uint32_t dl_handle(struct dl_cv *v, unsigned klass, uint32_t id, uint32_t reg)
{
   struct dl_mod *d = &v->d;
   struct dl_args a;
   a.n = 0;
   dl_arg(&a, d->t_i32, dl_ci(d, 57));
   dl_arg(&a, d->t_i8, dl_ci8(d, (int32_t)klass));
   dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)id));
   dl_arg(&a, d->t_i32, dl_ci(d, (int32_t)reg));
   dl_arg(&a, d->t_i1, dl_ci1(d, false));
   return dl_call(d, "dx.op.createHandle", d->t_handle, &a, 3);
}

/* A signature as metadata. */
static uint32_t dl_md_sig(struct dl_cv *v, const struct dl_sig *sig, unsigned n, bool input)
{
   struct dl_mod *d = &v->d;
   uint32_t els[DL_MAX_SIG];
   unsigned i;

   if (!n)
      return DL_NONE;
   for (i = 0; i < n; i++)
   {
      const struct dl_sig *e = &sig[i];
      unsigned kind = dl_semantic_kind(e->name);
      unsigned cols = 0, start = 0, c;
      unsigned interp;
      uint32_t f[11], idx;
      bool nowhere = e->reg == 0xFFFFFFFFu || dl_not_packed(v->stage, input, kind);

      for (c = 0; c < 4; c++)
         if ((e->mask >> c) & 1)
         {
            if (!cols)
               start = c;
            cols++;
         }
      if (input)
      {
         interp = v->stage == 0 ? e->interp : 0;
         /* a value the bytecode declares with no mode of its own */
         if (v->stage == 0 && !interp)
            interp = kind == 3 ? 4 : 1;
         /* a geometry stage's: as a vertex stage's outputs, the
          * primitive's id none */
         if (v->stage == 2)
            interp = kind == 10 ? 0 : kind == 3 ? 4 : e->comptype == 3 ? 2 : 1;
      }
      else if (v->stage == 0)
         interp = 0;
      else
         interp = kind == 3 ? 4 : e->comptype == 3 ? 2 : 1;
      idx   = dl_md_i32(d, (int32_t)e->index);
      f[0]  = dl_md_i32(d, (int32_t)i);
      f[1]  = dl_md_str(d, e->name);
      f[2]  = dl_md_i8(d, e->comptype == 3 ? 9 : e->comptype == 2 ? 4 : 5);
      f[3]  = dl_md_i8(d, (int32_t)kind);
      f[4]  = dl_md_node(d, &idx, 1);
      f[5]  = dl_md_i8(d, (int32_t)interp);
      f[6]  = dl_md_i32(d, 1);
      f[7]  = dl_md_i8(d, (int32_t)(cols ? cols : 1));
      f[8]  = dl_md_i32(d, nowhere ? -1 : (int32_t)e->reg);
      f[9]  = dl_md_i8(d, nowhere ? -1 : (int32_t)start);
      f[10] = DL_NONE;
      els[i] = dl_md_node(d, f, 11);
   }
   return dl_md_node(d, els, n);
}

/* The module's metadata: what it is, its resources, its entry point. */
static void dl_metadata(struct dl_cv *v, uint32_t main_fn, uint32_t main_type)
{
   struct dl_mod *d = &v->d;
   uint32_t f[12], list[DL_MAX_TEX], node, res[4], sigs[3], entry[5], props_ops[6], k[5];
   uint32_t res_type = dl_struct(d, "rslc.resource", &d->t_i32, 1);
   uint32_t res_ptr  = dl_ptr(d, res_type);
   uint32_t undef    = dl_undef(d, res_ptr);
   uint32_t resources, props = DL_NONE;
   unsigned i, n, np = 0;
   uint64_t flags;

   f[0] = dl_md_i32(d, 1);
   d->precise = v->precise ? dl_md_node(d, f, 1) : DL_NONE;
   f[1] = dl_md_i32(d, 0);
   node = dl_md_node(d, f, 2);
   dl_md_named(d, "dx.version", &node, 1);
   dl_md_named(d, "dx.valver", &node, 1);
   f[0] = dl_md_str(d, v->stage == 0 ? "ps" : v->stage == 1 ? "vs" : v->stage == 2 ? "gs" : "cs");
   f[1] = dl_md_i32(d, 6);
   f[2] = dl_md_i32(d, 0);
   node = dl_md_node(d, f, 3);
   dl_md_named(d, "dx.shaderModel", &node, 1);

   /* textures and buffers */
   n = 0;
   for (i = 0; i < DL_MAX_TEX; i++)
   {
      static const uint8_t shape[12] = { 0, 10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11 };
      const struct dl_res *t = &v->tex[i];
      uint32_t tag[2];
      if (!t->used)
         continue;
      f[0] = dl_md_i32(d, (int32_t)t->id);
      f[1] = dl_md_val(d, res_ptr, undef);
      f[2] = dl_md_str(d, "");
      f[3] = dl_md_i32(d, 0);
      f[4] = dl_md_i32(d, (int32_t)i);
      f[5] = dl_md_i32(d, 1);
      f[6] = dl_md_i32(d, t->dim < 12 ? shape[t->dim] : 0);
      f[7] = dl_md_i32(d, 0);
      if (t->dim == 11)
         f[8] = DL_NONE;
      else
      {
         tag[0] = dl_md_i32(d, 0);
         tag[1] = dl_md_i32(d, t->ret == 0 ? 9 : t->ret == 1 ? 4 : 5);
         f[8]   = dl_md_node(d, tag, 2);
      }
      list[n++] = dl_md_node(d, f, 9);
   }
   res[0] = n ? dl_md_node(d, list, n) : DL_NONE;
   /* buffers and images written to */
   n = 0;
   for (i = 0; i < DL_MAX_UAV; i++)
   {
      static const uint8_t shape[12] = { 0, 10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11 };
      const struct dl_res *u = &v->uav[i];
      uint32_t tag[2];
      if (!u->used)
         continue;
      f[0] = dl_md_i32(d, (int32_t)u->id);
      f[1] = dl_md_val(d, res_ptr, undef);
      f[2] = dl_md_str(d, "");
      f[3] = dl_md_i32(d, 0);
      f[4] = dl_md_i32(d, (int32_t)i);
      f[5] = dl_md_i32(d, 1);
      f[6] = dl_md_i32(d, u->dim < 12 ? shape[u->dim] : 0);
      f[7] = dl_md_val(d, d->t_i1, dl_ci1(d, u->glc != 0));
      f[8] = dl_md_val(d, d->t_i1, dl_ci1(d, false));
      f[9] = dl_md_val(d, d->t_i1, dl_ci1(d, false));
      if (u->dim == 11)
         f[10] = DL_NONE;
      else
      {
         /* its element: unorm 14, snorm 13, float 9, int 4, uint 5 */
         tag[0] = dl_md_i32(d, 0);
         tag[1] = dl_md_i32(d, u->norm == 1 ? 14 : u->norm == 2 ? 13
               : u->ret == 0 ? 9 : u->ret == 1 ? 4 : 5);
         f[10]  = dl_md_node(d, tag, 2);
      }
      list[n++] = dl_md_node(d, f, 11);
   }
   res[1] = n ? dl_md_node(d, list, n) : DL_NONE;
   n      = 0;
   for (i = 0; i < DL_MAX_CB; i++)
   {
      if (!v->cb[i].used)
         continue;
      f[0] = dl_md_i32(d, (int32_t)v->cb[i].id);
      f[1] = dl_md_val(d, res_ptr, undef);
      f[2] = dl_md_str(d, "");
      f[3] = dl_md_i32(d, 0);
      f[4] = dl_md_i32(d, (int32_t)i);
      f[5] = dl_md_i32(d, 1);
      f[6] = dl_md_i32(d, (int32_t)(v->cb[i].size * 16));
      f[7] = DL_NONE;
      list[n++] = dl_md_node(d, f, 8);
   }
   res[2] = n ? dl_md_node(d, list, n) : DL_NONE;
   n      = 0;
   for (i = 0; i < DL_MAX_SMP; i++)
   {
      if (!v->smp[i].used)
         continue;
      f[0] = dl_md_i32(d, (int32_t)v->smp[i].id);
      f[1] = dl_md_val(d, res_ptr, undef);
      f[2] = dl_md_str(d, "");
      f[3] = dl_md_i32(d, 0);
      f[4] = dl_md_i32(d, (int32_t)i);
      f[5] = dl_md_i32(d, 1);
      f[6] = dl_md_i32(d, v->smp[i].cmp ? 1 : 0);
      f[7] = DL_NONE;
      list[n++] = dl_md_node(d, f, 8);
   }
   res[3] = n ? dl_md_node(d, list, n) : DL_NONE;
   if (res[0] != DL_NONE || res[1] != DL_NONE || res[2] != DL_NONE || res[3] != DL_NONE)
   {
      resources = dl_md_node(d, res, 4);
      dl_md_named(d, "dx.resources", &resources, 1);
   }
   else
      resources = DL_NONE;

   sigs[0] = dl_md_sig(v, v->isig, v->nisig, true);
   sigs[1] = dl_md_sig(v, v->osig, v->nosig, false);
   sigs[2] = DL_NONE;
   /* the shader's flags: raw and structured buffers, typed loads of an
    * image written to, the stencil reference */
   flags = (v->raw_buffers ? 0x10u : 0) | (v->typed_uav_loads ? 0x2000u : 0)
      | (v->writes_stencil ? 0x800u : 0);
   if (flags)
   {
      props_ops[np++] = dl_md_i32(d, 0);
      props_ops[np++] = dl_md_val(d, d->t_i64, dl_const(d, d->t_i64, DL_C_INT, (int64_t)flags));
   }
   if (v->stage == 2)
   {
      /* the primitive taken, the vertices written at most, the streams,
       * the strip made, the instances */
      k[0] = dl_md_i32(d, (int32_t)v->gs_in);
      k[1] = dl_md_i32(d, (int32_t)v->gs_max);
      k[2] = dl_md_i32(d, (int32_t)(v->gs_streams ? v->gs_streams : 1));
      k[3] = dl_md_i32(d, (int32_t)v->gs_topology);
      k[4] = dl_md_i32(d, (int32_t)v->gs_instances);
      props_ops[np++] = dl_md_i32(d, 1);
      props_ops[np++] = dl_md_node(d, k, 5);
   }
   if (v->stage == 5)
   {
      k[0] = dl_md_i32(d, (int32_t)v->threads[0]);
      k[1] = dl_md_i32(d, (int32_t)v->threads[1]);
      k[2] = dl_md_i32(d, (int32_t)v->threads[2]);
      props_ops[np++] = dl_md_i32(d, 4);
      props_ops[np++] = dl_md_node(d, k, 3);
   }
   if (np)
      props = dl_md_node(d, props_ops, np);
   entry[0] = dl_md_val(d, dl_ptr(d, main_type), main_fn);
   entry[1] = dl_md_str(d, "main");
   entry[2] = v->stage == 5 ? DL_NONE : dl_md_node(d, sigs, 3);
   entry[3] = resources;
   entry[4] = props;
   node     = dl_md_node(d, entry, 5);
   dl_md_named(d, "dx.entryPoints", &node, 1);
}

/* --- the container --- */

static void dl_put32(uint8_t *p, uint32_t x)
{
   p[0] = (uint8_t)x;
   p[1] = (uint8_t)(x >> 8);
   p[2] = (uint8_t)(x >> 16);
   p[3] = (uint8_t)(x >> 24);
}

static void dl_out32(struct dl_mod *d, struct rslc_pbuf *pb, uint32_t x)
{
   uint8_t b[4];
   b[0] = (uint8_t)x;
   b[1] = (uint8_t)(x >> 8);
   b[2] = (uint8_t)(x >> 16);
   b[3] = (uint8_t)(x >> 24);
   dl_put(d, pb, b, 4);
}

/* ISG1 / OSG1: the signature as the runtime links stages by. */
static void dl_sig_part(struct dl_cv *v, struct rslc_pbuf *pb, const struct dl_sig *sig, unsigned n,
      bool input)
{
   struct dl_mod *d = &v->d;
   uint32_t names = 8 + 32 * n, at[DL_MAX_SIG], key[DL_MAX_SIG];
   unsigned kinds[DL_MAX_SIG], order[DL_MAX_SIG];
   unsigned i, j;

   /* the elements by where they are packed: register, then column, an
    * element with no register after all, as the validator writes them */
   for (i = 0; i < n; i++)
   {
      unsigned col = 0;
      kinds[i] = dl_semantic_kind(sig[i].name);
      while (col < 3 && !((sig[i].mask >> col) & 1))
         col++;
      key[i] = sig[i].reg == 0xFFFFFFFFu || dl_not_packed(v->stage, input, kinds[i])
         ? 0xFFFFFFFFu : (sig[i].reg << 2) | col;
      for (j = i; j > 0 && key[order[j - 1]] > key[i]; j--)
         order[j] = order[j - 1];
      order[j] = i;
   }
   /* the names in the elements' own order: a system value's stored
    * once, any other name each time */
   for (i = 0; i < n; i++)
   {
      for (j = 0; kinds[i] && j < i && kinds[j] != kinds[i]; j++) { }
      if (kinds[i] && j < i)
         at[i] = at[j];
      else
      {
         at[i]  = names;
         names += (uint32_t)strlen(sig[i].name) + 1;
      }
   }
   dl_out32(d, pb, n);
   dl_out32(d, pb, 8);
   for (i = 0; i < n; i++)
   {
      unsigned e = order[i];
      bool unpacked = key[e] == 0xFFFFFFFFu;
      uint8_t tail[4];
      dl_out32(d, pb, sig[e].stream);
      dl_out32(d, pb, at[e]);
      dl_out32(d, pb, sig[e].index);
      dl_out32(d, pb, dl_kind_sysval(kinds[e]));
      dl_out32(d, pb, sig[e].comptype);
      dl_out32(d, pb, unpacked ? 0xFFFFFFFFu : sig[e].reg);
      tail[0] = unpacked ? (uint8_t)1 : sig[e].mask;
      /* validator 1.0's: an output is never written outside its mask */
      tail[1] = (uint8_t)(input ? 0 : ~tail[0]);
      tail[2] = tail[3] = 0;
      dl_put(d, pb, tail, 4);
      dl_out32(d, pb, 0);
   }
   for (i = 0; i < n; i++)
   {
      for (j = 0; j < i && at[j] != at[i]; j++) { }
      if (j == i)
         dl_put(d, pb, sig[i].name, strlen(sig[i].name) + 1);
   }
}

/* PSV0: what a pipeline is checked against. */
static void dl_psv_part(struct dl_cv *v, struct rslc_pbuf *pb)
{
   struct dl_mod *d = &v->d;
   uint8_t info[24];
   unsigned i, n = 0;

   memset(info, 0, sizeof(info));
   if (v->stage == 2)
   {
      /* the primitive taken, the strip made, the streams, a position */
      dl_put32(info, v->gs_in);
      dl_put32(info + 4, v->gs_topology);
      dl_put32(info + 8, v->gs_streams ? v->gs_streams : 1);
      for (i = 0; i < v->nosig; i++)
         if (dl_semantic_kind(v->osig[i].name) == 3)
            info[12] = 1;
   }
   else if (v->stage == 5)
   {
   }
   else if (v->stage == 0)
   {
      info[0] = v->writes_depth ? 1 : 0;
      /* run per sample: the sample's index, or a value taken at it */
      for (i = 0; i < v->nisig; i++)
         if (dl_semantic_kind(v->isig[i].name) == 12
               || v->isig[i].interp == 6 || v->isig[i].interp == 7)
            info[1] = 1;
   }
   else
   {
      for (i = 0; i < v->nosig; i++)
         if (dl_semantic_kind(v->osig[i].name) == 3)
            info[0] = 1;
   }
   info[20] = info[21] = info[22] = info[23] = 0xFF;
   dl_out32(d, pb, 24);
   dl_put(d, pb, info, 24);
   for (i = 0; i < DL_MAX_TEX; i++)
      n += v->tex[i].used;
   for (i = 0; i < DL_MAX_SMP; i++)
      n += v->smp[i].used;
   for (i = 0; i < DL_MAX_CB; i++)
      n += v->cb[i].used;
   for (i = 0; i < DL_MAX_UAV; i++)
      n += v->uav[i].used;
   dl_out32(d, pb, n);
   if (!n)
      return;
   dl_out32(d, pb, 16);
   /* in the validator's order: constant buffers 2, samplers 1, typed
    * textures and buffers 3, raw buffers 4 */
   for (i = 0; i < DL_MAX_CB; i++)
      if (v->cb[i].used)
      {
         dl_out32(d, pb, 2);
         dl_out32(d, pb, 0);
         dl_out32(d, pb, i);
         dl_out32(d, pb, i);
      }
   for (i = 0; i < DL_MAX_SMP; i++)
      if (v->smp[i].used)
      {
         dl_out32(d, pb, 1);
         dl_out32(d, pb, 0);
         dl_out32(d, pb, i);
         dl_out32(d, pb, i);
      }
   for (i = 0; i < DL_MAX_TEX; i++)
      if (v->tex[i].used)
      {
         dl_out32(d, pb, v->tex[i].dim == 11 ? 4 : 3);
         dl_out32(d, pb, 0);
         dl_out32(d, pb, i);
         dl_out32(d, pb, i);
      }
   /* typed buffers and images written to 6, raw buffers 7 */
   for (i = 0; i < DL_MAX_UAV; i++)
      if (v->uav[i].used)
      {
         dl_out32(d, pb, v->uav[i].dim == 11 ? 7 : 6);
         dl_out32(d, pb, 0);
         dl_out32(d, pb, i);
         dl_out32(d, pb, i);
      }
}

static void dl_part(struct dl_mod *d, struct rslc_pbuf *out, const char *tag, const struct rslc_pbuf *body)
{
   dl_put(d, out, tag, 4);
   dl_out32(d, out, (uint32_t)body->len);
   dl_put(d, out, body->data, body->len);
}

bool rslc_dxil_from_dxbc(struct rslc_ctx *c, const uint8_t *dxbc, size_t len, struct rslc_pbuf *out)
{
   struct dl_cv *v = (struct dl_cv*)rslc_arena_zalloc(c, sizeof(*v));
   struct dl_mod *d;
   struct rslc_pbuf part[5];
   static const char *const tags[5] = { "SFI0", "ISG1", "OSG1", "PSV0", "DXIL" };
   const uint8_t *chunk;
   const uint32_t *prog, *p;
   uint32_t size, words, main_type, main_fn, i, c4;
   uint32_t m[5];
   int pass;
   bool ok;

   if (!v)
      return false;
   d    = &v->d;
   d->c = c;
   memset(part, 0, sizeof(part));
   ok = rslc_pbuf_init(c, &d->types, 0, 1024) && rslc_pbuf_init(c, &d->type_ops, 0, 1024)
      && rslc_pbuf_init(c, &d->consts, 0, 4096) && rslc_pbuf_init(c, &d->fns, 0, 1024)
      && rslc_pbuf_init(c, &d->globals, 0, 64)
      && rslc_pbuf_init(c, &d->insts, 0, 16384) && rslc_pbuf_init(c, &d->ops, 0, 16384)
      && rslc_pbuf_init(c, &d->mds, 0, 2048) && rslc_pbuf_init(c, &d->named, 0, 256) && rslc_pbuf_init(c, &d->md_ops, 0, 4096)
      && rslc_pbuf_init(c, &d->labels, 0, 1024) && rslc_pbuf_init(c, &d->out, 0, 16384)
      && rslc_pbuf_init(c, &v->case_labels, 0, 256);
   for (i = 0; ok && i < 5; i++)
      ok = rslc_pbuf_init(c, &part[i], 0, 1024);
   if (!ok)
      goto done;
   d->gen        = 2;
   d->terminated = true;
   memset(v->bool_i32, 0xFF, sizeof(v->bool_i32));
   memset(v->cast_i, 0xFF, sizeof(v->cast_i));
   memset(v->cast_f, 0xFF, sizeof(v->cast_f));

   /* the bytecode's parts */
   chunk = dl_chunk(dxbc, len, "ISGN", NULL, &size);
   if (!dl_read_sig(v, chunk, size, v->isig, &v->nisig, false))
      dl_fail(d, "no input signature");
   chunk = dl_chunk(dxbc, len, "OSG5", NULL, &size);
   if (chunk)
   {
      if (!dl_read_sig(v, chunk, size, v->osig, &v->nosig, true))
         dl_fail(d, "no output signature");
   }
   else
   {
      chunk = dl_chunk(dxbc, len, "OSGN", NULL, &size);
      if (!dl_read_sig(v, chunk, size, v->osig, &v->nosig, false))
         dl_fail(d, "no output signature");
   }
   chunk = dl_chunk(dxbc, len, "SHEX", "SHDR", &size);
   if (!chunk || size < 8 || (size & 3) || ((size_t)(chunk - dxbc) & 3))
      dl_fail(d, "no program");
   if (d->failed)
      goto done;
   prog  = (const uint32_t*)(const void*)chunk;
   words = prog[1];
   if (words < 2 || words > size / 4)
   {
      dl_fail(d, "a program of no length");
      goto done;
   }
   v->stage = prog[0] >> 16;
   if (v->stage != 0 && v->stage != 1 && v->stage != 2 && v->stage != 5)
   {
      dl_fail(d, "pixel, vertex, geometry and compute stages only");
      goto done;
   }
   v->threads[0] = v->threads[1] = v->threads[2] = 1;
   v->gs_instances = 1;
   v->prog_end = prog + words;
   for (i = 0; i < v->nosig; i++)
   {
      unsigned kind = dl_semantic_kind(v->osig[i].name);
      if (kind >= 17 && kind <= 19)
         v->writes_depth = true;
      if (kind == 20)
         v->writes_stencil = true;
   }

   /* the declarations, twice: to count, to keep */
   for (pass = 0; pass < 2 && !d->failed; pass++)
   {
      for (p = prog + 2; p < v->prog_end && !d->failed; )
      {
         struct dl_ins in;
         if (!dl_read_ins(v, p, v->prog_end, &in))
            break;
         if (dl_is_decl(in.op))
            dl_declare(v, &in, p, pass == 1);
         p = in.next;
      }
      if (pass == 0)
      {
         v->slots  = (struct dl_slot*)rslc_arena_zalloc(c, (v->ntemps * 4 + 1) * sizeof(struct dl_slot));
         v->xtemps = (struct dl_xtemp*)rslc_arena_zalloc(c, (v->nxtemps + 1) * sizeof(struct dl_xtemp));
         if (!v->slots || !v->xtemps)
            d->failed = true;
      }
   }
   for (p = prog + 2; p < v->prog_end && !d->failed; )
   {
      struct dl_ins in;
      if (!dl_read_ins(v, p, v->prog_end, &in))
         break;
      if (!dl_is_decl(in.op))
         dl_survey(v, &in);
      p = in.next;
   }
   if (d->failed)
      goto done;

   /* the types everything uses */
   d->t_void  = dl_type(d, DL_T_VOID, 0, 0, NULL, NULL);
   d->t_float = dl_type(d, DL_T_FLOAT, 0, 0, NULL, NULL);
   d->t_i1    = dl_type(d, DL_T_INT, 1, 0, NULL, NULL);
   d->t_i8    = dl_type(d, DL_T_INT, 8, 0, NULL, NULL);
   d->t_i32   = dl_type(d, DL_T_INT, 32, 0, NULL, NULL);
   d->t_i64   = dl_type(d, DL_T_INT, 64, 0, NULL, NULL);
   m[0]        = dl_ptr(d, d->t_i8);
   d->t_handle = dl_struct(d, "dx.types.Handle", m, 1);
   m[0] = m[1] = m[2] = m[3] = d->t_float;
   m[4]          = d->t_i32;
   d->t_resret_f = dl_struct(d, "dx.types.ResRet.f32", m, 5);
   d->t_cbret_f  = dl_struct(d, "dx.types.CBufRet.f32", m, 4);
   m[0] = m[1] = m[2] = m[3] = d->t_i32;
   d->t_resret_i = dl_struct(d, "dx.types.ResRet.i32", m, 5);
   d->t_cbret_i  = dl_struct(d, "dx.types.CBufRet.i32", m, 4);
   d->t_dims     = dl_struct(d, "dx.types.Dimensions", m, 4);
   d->t_twoi32   = dl_struct(d, "dx.types.twoi32", m, 2);
   m[1]          = d->t_i1;
   d->t_i32c     = dl_struct(d, "dx.types.i32c", m, 2);
   main_type     = dl_type(d, DL_T_FUNC, 0, d->t_void, NULL, NULL);
   main_fn       = dl_fn(d, "main", main_type, false, 0);

   /* the function: its stack, its resources, the program */
   dl_label_place(d, dl_label_new(d));
   for (i = 0; i < v->ntemps * 4; i++)
   {
      struct dl_slot *s = &v->slots[i];
      if (!s->used)
         continue;
      s->is_float = s->votes > 0;
      s->ptr      = dl_alloca(d, s->is_float ? d->t_float : d->t_i32);
   }
   for (i = 0; i < v->nxtemps; i++)
   {
      struct dl_xtemp *x = &v->xtemps[i];
      if (!x->size)
         continue;
      x->type = dl_type(d, DL_T_ARRAY, x->size * 4, d->t_i32, NULL, NULL);
      x->ptr  = dl_alloca(d, x->type);
   }
   c4 = 0;
   for (i = 0; i < DL_MAX_TEX; i++)
      if (v->tex[i].used)
      {
         v->tex[i].id     = c4++;
         v->tex[i].handle = dl_handle(v, 0, v->tex[i].id, i);
      }
   v->ntex = c4;
   c4      = 0;
   for (i = 0; i < DL_MAX_CB; i++)
      if (v->cb[i].used)
      {
         v->cb[i].id     = c4++;
         v->cb[i].handle = dl_handle(v, 2, v->cb[i].id, i);
      }
   v->ncb = c4;
   c4     = 0;
   for (i = 0; i < DL_MAX_SMP; i++)
      if (v->smp[i].used)
      {
         v->smp[i].id     = c4++;
         v->smp[i].handle = dl_handle(v, 3, v->smp[i].id, i);
      }
   v->nsmp = c4;
   c4      = 0;
   for (i = 0; i < DL_MAX_UAV; i++)
      if (v->uav[i].used)
      {
         v->uav[i].id     = c4++;
         v->uav[i].handle = dl_handle(v, 1, v->uav[i].id, i);
      }
   v->nuav = c4;
   for (i = 0; i < DL_MAX_TGSM; i++)
      if (v->tgsm[i].words)
         v->tgsm[i].ref = dl_global(d, v->tgsm[i].words);
   for (p = prog + 2; p < v->prog_end && !d->failed; )
   {
      struct dl_ins in;
      if (!dl_read_ins(v, p, v->prog_end, &in))
         break;
      if (!dl_is_decl(in.op))
         dl_convert(v, &in);
      p = in.next;
   }
   if (!d->terminated)
      dl_inst(d, DL_I_RET, 0, 0, NULL, 0, false);
   if (v->nnest)
      dl_fail(d, "a program that ends inside a block");
   dl_metadata(v, main_fn, main_type);
   dl_write_module(d);
   if (d->failed)
      goto done;

   /* the container's parts */
   /* the features asked of the device: the stencil reference, loads
    * from what is written to */
   dl_out32(d, &part[0], (v->writes_stencil ? 0x200u : 0) | (v->typed_uav_loads ? 0x800u : 0));
   dl_out32(d, &part[0], 0);
   dl_sig_part(v, &part[1], v->isig, v->nisig, true);
   dl_sig_part(v, &part[2], v->osig, v->nosig, false);
   dl_psv_part(v, &part[3]);
   dl_out32(d, &part[4], (v->stage << 16) | (6u << 4));
   dl_out32(d, &part[4], (uint32_t)((24 + d->out.len) / 4));
   dl_out32(d, &part[4], 0x4C495844u);
   dl_out32(d, &part[4], 0x100);
   dl_out32(d, &part[4], 16);
   dl_out32(d, &part[4], (uint32_t)d->out.len);
   dl_put(d, &part[4], d->out.data, d->out.len);
   {
      uint32_t off   = 32 + 5 * 4;
      uint32_t total = off;
      size_t   start = out->len;
      uint8_t  zero[16];
      for (i = 0; i < 5; i++)
         total += 8 + (uint32_t)part[i].len;
      memset(zero, 0, sizeof(zero));
      dl_put(d, out, "DXBC", 4);
      dl_put(d, out, zero, 16);
      dl_out32(d, out, 1);
      dl_out32(d, out, total);
      dl_out32(d, out, 5);
      for (i = 0; i < 5; i++)
      {
         dl_out32(d, out, off);
         off += 8 + (uint32_t)part[i].len;
      }
      for (i = 0; i < 5; i++)
         dl_part(d, out, tags[i], &part[i]);
      if (!d->failed)
         rslc_dx_checksum(out->data + start, total);
      /* the parts are not padded, so the container is a byte count of
       * its own; the words it is handed back in are padded after it */
      while ((out->len - start) & 3)
      {
         uint8_t z = 0;
         dl_put(d, out, &z, 1);
      }
   }

done:
   rslc_pbuf_free(c, &d->types);
   rslc_pbuf_free(c, &d->type_ops);
   rslc_pbuf_free(c, &d->consts);
   rslc_pbuf_free(c, &d->fns);
   rslc_pbuf_free(c, &d->globals);
   rslc_pbuf_free(c, &d->insts);
   rslc_pbuf_free(c, &d->ops);
   rslc_pbuf_free(c, &d->mds);
   rslc_pbuf_free(c, &d->named);
   rslc_pbuf_free(c, &d->md_ops);
   rslc_pbuf_free(c, &d->labels);
   rslc_pbuf_free(c, &d->out);
   rslc_pbuf_free(c, &v->case_labels);
   for (i = 0; i < 5; i++)
      rslc_pbuf_free(c, &part[i]);
   if (d->failed && !c->failed)
      rslc_err(c, "dxil: out of memory", NULL, 0);
   return !d->failed && ok;
}

#endif /* RSLC_EXTENDED && !RSLC_NO_DXBC */
