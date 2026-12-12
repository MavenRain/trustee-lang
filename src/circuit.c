/* Shared field-parametric Constraint IR (CIR): the field helpers, the
 * in-process E-4 satisfaction checker, the S6b U9 zkProve lowering
 * (BN254 PLONKish for F, NonZero (F p), and Prod), and the circuit
 * summary.
 * C99 and TinyCC safe: no 128-bit integers, no default in enum switches. */
#include "cir.h"

#include <string.h>

#include "base/field.h"

#define CIR_LOWER_DEPTH_MAX 256u
#define CIR_BINDERS_MAX 128u
#define CIR_SHIFT32 4294967296ULL

/* ---- 1. Field arithmetic (BN254 Fr and Goldilocks F_p) ---- */

CirVal cir_val_zero(void) {
  CirVal v;
  v.w[0] = 0u;
  v.w[1] = 0u;
  v.w[2] = 0u;
  v.w[3] = 0u;
  return v;
}

CirVal cir_val_one(void) {
  CirVal v;
  v.w[0] = 1u;
  v.w[1] = 0u;
  v.w[2] = 0u;
  v.w[3] = 0u;
  return v;
}

CirVal cir_val_u64(CirField field, uint64_t x) {
  CirVal v = cir_val_zero();
  switch (field) {
    case CIR_FIELD_BN254:
      v.w[0] = x;
      break;
    case CIR_FIELD_GOLDILOCKS:
      v.w[0] = fg_from_u64(x);
      break;
  }
  return v;
}

int cir_val_is_zero(const CirVal *a) {
  return (a->w[0] | a->w[1] | a->w[2] | a->w[3]) == 0u ? 1 : 0;
}

int cir_val_eq(const CirVal *a, const CirVal *b) {
  return a->w[0] == b->w[0] && a->w[1] == b->w[1] && a->w[2] == b->w[2] && a->w[3] == b->w[3] ? 1 : 0;
}

int cir_val_canonical(CirField field, const CirVal *a) {
  Fe fe;
  switch (field) {
    case CIR_FIELD_BN254:
      return fr_from_u64x4(&fe, a->w);
    case CIR_FIELD_GOLDILOCKS:
      return a->w[0] < FG_MODULUS && a->w[1] == 0u && a->w[2] == 0u && a->w[3] == 0u ? 1 : 0;
  }
  return 0;
}

void cir_val_add(CirField field, CirVal *out, const CirVal *a, const CirVal *b) {
  Fe fa, fb, fc;
  CirVal r = cir_val_zero();
  switch (field) {
    case CIR_FIELD_BN254:
      (void)fr_from_u64x4(&fa, a->w);
      (void)fr_from_u64x4(&fb, b->w);
      fr_add(&fc, &fa, &fb);
      fr_to_u64x4(r.w, &fc);
      break;
    case CIR_FIELD_GOLDILOCKS:
      r.w[0] = fg_add(a->w[0], b->w[0]);
      break;
  }
  *out = r;
}

void cir_val_sub(CirField field, CirVal *out, const CirVal *a, const CirVal *b) {
  Fe fa, fb, fc;
  CirVal r = cir_val_zero();
  switch (field) {
    case CIR_FIELD_BN254:
      (void)fr_from_u64x4(&fa, a->w);
      (void)fr_from_u64x4(&fb, b->w);
      fr_sub(&fc, &fa, &fb);
      fr_to_u64x4(r.w, &fc);
      break;
    case CIR_FIELD_GOLDILOCKS:
      r.w[0] = fg_sub(a->w[0], b->w[0]);
      break;
  }
  *out = r;
}

void cir_val_mul(CirField field, CirVal *out, const CirVal *a, const CirVal *b) {
  Fe fa, fb, fc;
  CirVal r = cir_val_zero();
  switch (field) {
    case CIR_FIELD_BN254:
      (void)fr_from_u64x4(&fa, a->w);
      (void)fr_from_u64x4(&fb, b->w);
      fr_mul(&fc, &fa, &fb);
      fr_to_u64x4(r.w, &fc);
      break;
    case CIR_FIELD_GOLDILOCKS:
      r.w[0] = fg_mul(a->w[0], b->w[0]);
      break;
  }
  *out = r;
}

void cir_val_neg(CirField field, CirVal *out, const CirVal *a) {
  Fe fa, fc;
  CirVal r = cir_val_zero();
  switch (field) {
    case CIR_FIELD_BN254:
      (void)fr_from_u64x4(&fa, a->w);
      fr_neg(&fc, &fa);
      fr_to_u64x4(r.w, &fc);
      break;
    case CIR_FIELD_GOLDILOCKS:
      r.w[0] = fg_neg(a->w[0]);
      break;
  }
  *out = r;
}

int cir_val_inv(CirField field, CirVal *out, const CirVal *a) {
  Fe fa, fc;
  CirVal r = cir_val_zero();
  switch (field) {
    case CIR_FIELD_BN254:
      (void)fr_from_u64x4(&fa, a->w);
      if (!fr_inv(&fc, &fa))
        return 0;
      fr_to_u64x4(r.w, &fc);
      break;
    case CIR_FIELD_GOLDILOCKS:
      if (!fg_inv(&r.w[0], a->w[0]))
        return 0;
      break;
  }
  *out = r;
  return 1;
}

/* ---- 2. In-process E-4 checker ---- */

static int cir_cell_read(const CirCircuit *c, CirColKind ck, uint32_t col, uint32_t row, CirVal *out, Diag *diag) {
  if (row >= c->rows)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "row %u is out of range %u", row, c->rows);
  switch (ck) {
    case CIR_COL_ADVICE:
      if (col >= c->advice_count)
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "advice col %u is out of range %u", col, c->advice_count);
      *out = c->advice[col][row];
      return 1;
    case CIR_COL_FIXED:
      if (col >= c->fixed_count)
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "fixed col %u is out of range %u", col, c->fixed_count);
      *out = c->fixed[col][row];
      return 1;
    case CIR_COL_INSTANCE:
      if (col >= c->instance_count)
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "instance col %u is out of range %u", col, c->instance_count);
      *out = c->instance[col][row];
      return 1;
  }
  return 0;
}

static int cir_eval_expr(const CirCircuit *c, const CirExpr *e, uint32_t row, uint32_t depth, CirVal *out, Diag *diag) {
  CirVal a, b;
  if (e == NULL)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "null constraint expression");
  if (depth > CIR_MAX_EXPR_DEPTH)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "constraint expression exceeds depth %u", CIR_MAX_EXPR_DEPTH);
  switch (e->kind) {
    case CIR_EXPR_CONST:
      if (!cir_val_canonical(c->field, &e->val))
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "non-canonical constant in constraint");
      *out = e->val;
      return 1;
    case CIR_EXPR_QUERY: {
      int64_t n = (int64_t)c->rows;
      int64_t at = ((int64_t)row + ((int64_t)e->rot % n) + n) % n;
      return cir_cell_read(c, e->col_kind, e->col, (uint32_t)at, out, diag);
    }
    case CIR_EXPR_NEG:
      if (!cir_eval_expr(c, e->a, row, depth + 1u, &a, diag))
        return 0;
      cir_val_neg(c->field, out, &a);
      return 1;
    case CIR_EXPR_ADD:
      if (!cir_eval_expr(c, e->a, row, depth + 1u, &a, diag) || !cir_eval_expr(c, e->b, row, depth + 1u, &b, diag))
        return 0;
      cir_val_add(c->field, out, &a, &b);
      return 1;
    case CIR_EXPR_MUL:
      if (!cir_eval_expr(c, e->a, row, depth + 1u, &a, diag) || !cir_eval_expr(c, e->b, row, depth + 1u, &b, diag))
        return 0;
      cir_val_mul(c->field, out, &a, &b);
      return 1;
  }
  return 0;
}

static int cir_check_lookup(const CirCircuit *c, const CirLookup *lk, Diag *diag) {
  CirVal in_tup[CIR_MAX_COLS];
  CirVal tab_tup[CIR_MAX_COLS];
  uint32_t row, trow, j;
  if (lk->width == 0u || lk->width > CIR_MAX_COLS)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "lookup %s has invalid width %u", lk->name, lk->width);
  for (row = 0; row < c->rows; row++) {
    int found = 0;
    for (j = 0; j < lk->width; j++) {
      if (!cir_eval_expr(c, lk->inputs[j], row, 0u, &in_tup[j], diag))
        return 0;
    }
    for (trow = 0; trow < c->rows && !found; trow++) {
      int match = 1;
      for (j = 0; j < lk->width && match; j++) {
        if (!cir_eval_expr(c, lk->tables[j], trow, 0u, &tab_tup[j], diag))
          return 0;
        match = cir_val_eq(&in_tup[j], &tab_tup[j]);
      }
      if (match)
        found = 1;
    }
    if (!found)
      return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "lookup %s fails on row %u", lk->name, row);
  }
  return 1;
}

int cir_check(const CirCircuit *c, Diag *diag) {
  uint32_t col, row, i, g, p;
  if (c->k > CIR_MAX_K || c->rows != (1u << c->k) || c->rows == 0u)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "invalid domain size k=%u rows=%u", c->k, c->rows);
  if (c->advice_count > CIR_MAX_COLS || c->fixed_count > CIR_MAX_COLS || c->instance_count > CIR_MAX_COLS)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "column count exceeds %u", CIR_MAX_COLS);
  switch (c->mode) {
    case CIR_MODE_PLONKISH:
      if (c->used_rows + CIR_PLONKISH_BLINDING > c->rows)
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "used_rows %u leaves no room for blinding", c->used_rows);
      break;
    case CIR_MODE_AIR:
      if (c->used_rows > c->rows)
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "used_rows %u exceeds rows %u", c->used_rows, c->rows);
      break;
  }
  for (col = 0; col < c->advice_count; col++) {
    for (row = 0; row < c->rows; row++) {
      if (!cir_val_canonical(c->field, &c->advice[col][row]))
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "non-canonical advice value at col %u row %u", col, row);
    }
  }
  for (col = 0; col < c->fixed_count; col++) {
    for (row = 0; row < c->rows; row++) {
      if (!cir_val_canonical(c->field, &c->fixed[col][row]))
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "non-canonical fixed value at col %u row %u", col, row);
    }
  }
  for (col = 0; col < c->instance_count; col++) {
    for (row = 0; row < c->rows; row++) {
      if (!cir_val_canonical(c->field, &c->instance[col][row]))
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "non-canonical instance value at col %u row %u", col, row);
    }
  }
  for (g = 0; g < c->gate_count; g++) {
    const CirGate *gate = &c->gates[g];
    for (p = 0; p < gate->poly_count; p++) {
      for (row = 0; row < c->rows; row++) {
        CirVal v;
        if (!cir_eval_expr(c, gate->polys[p], row, 0u, &v, diag))
          return 0;
        if (!cir_val_is_zero(&v))
          return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "gate %s poly %u fails on row %u", gate->name, p, row);
      }
    }
  }
  for (i = 0; i < c->copy_count; i++) {
    CirVal va, vb;
    const CirCopy *cp = &c->copies[i];
    if (!cir_cell_read(c, cp->a.kind, cp->a.col, cp->a.row, &va, diag))
      return 0;
    if (!cir_cell_read(c, cp->b.kind, cp->b.col, cp->b.row, &vb, diag))
      return 0;
    if (!cir_val_eq(&va, &vb))
      return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "copy %u does not hold", i);
  }
  for (i = 0; i < c->lookup_count; i++) {
    if (!cir_check_lookup(c, &c->lookups[i], diag))
      return 0;
  }
  for (i = 0; i < c->boundary_count; i++) {
    CirVal got, want;
    const CirBoundary *bd = &c->boundaries[i];
    if (!cir_cell_read(c, CIR_COL_ADVICE, bd->col, bd->row, &got, diag))
      return 0;
    if (bd->is_pub) {
      if (bd->pub_idx >= c->public_count)
        return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "boundary %u public index %u out of range", i, bd->pub_idx);
      if (!cir_cell_read(c, CIR_COL_INSTANCE, 0u, bd->pub_idx, &want, diag))
        return 0;
    } else {
      want = bd->val;
    }
    if (!cir_val_eq(&got, &want))
      return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "boundary %u at col %u row %u fails", i, bd->col, bd->row);
  }
  return 1;
}

/* ---- 3. Expression builders ---- */

static CirExpr *cir_expr_new(Arena *arena, Diag *diag, const char *def, CirExprKind kind) {
  CirExpr *e = arena_alloc(arena, sizeof *e);
  if (e == NULL) {
    diag_fail(diag, "OOM", def, "out of memory");
    return NULL;
  }
  e->kind = kind;
  return e;
}

static const CirExpr *cir_ex_const(Arena *arena, Diag *diag, const char *def, CirVal val) {
  CirExpr *e = cir_expr_new(arena, diag, def, CIR_EXPR_CONST);
  if (e != NULL)
    e->val = val;
  return e;
}

static const CirExpr *cir_ex_query(Arena *arena, Diag *diag, const char *def, CirColKind ck, uint32_t col, int32_t rot) {
  CirExpr *e = cir_expr_new(arena, diag, def, CIR_EXPR_QUERY);
  if (e != NULL) {
    e->col_kind = ck;
    e->col = col;
    e->rot = rot;
  }
  return e;
}

static const CirExpr *cir_ex_neg(Arena *arena, Diag *diag, const char *def, const CirExpr *a) {
  CirExpr *e = a == NULL ? NULL : cir_expr_new(arena, diag, def, CIR_EXPR_NEG);
  if (e != NULL)
    e->a = a;
  return e;
}

static const CirExpr *cir_ex_bin(Arena *arena, Diag *diag, const char *def, CirExprKind kind, const CirExpr *a, const CirExpr *b) {
  CirExpr *e = a == NULL || b == NULL ? NULL : cir_expr_new(arena, diag, def, kind);
  if (e != NULL) {
    e->a = a;
    e->b = b;
  }
  return e;
}

static const CirExpr *cir_ex_add(Arena *arena, Diag *diag, const char *def, const CirExpr *a, const CirExpr *b) {
  return cir_ex_bin(arena, diag, def, CIR_EXPR_ADD, a, b);
}

static const CirExpr *cir_ex_mul(Arena *arena, Diag *diag, const char *def, const CirExpr *a, const CirExpr *b) {
  return cir_ex_bin(arena, diag, def, CIR_EXPR_MUL, a, b);
}

static const CirExpr *cir_ex_sub(Arena *arena, Diag *diag, const char *def, const CirExpr *a, const CirExpr *b) {
  return cir_ex_add(arena, diag, def, a, cir_ex_neg(arena, diag, def, b));
}

/* ---- 4. Internal SSA circuit graph ---- */

typedef enum {
  WTY_FIELD,
  WTY_NONZERO,
  WTY_BOOL,
  WTY_U32,
  WTY_U64
} WireType;

typedef enum {
  SSA_PUB,
  SSA_WIT,
  SSA_CONST,
  SSA_ADD,
  SSA_SUB,
  SSA_MUL,
  SSA_NEG,
  SSA_INV,
  SSA_BOOL_NOT,
  SSA_BOOL_AND,
  SSA_BOOL_OR,
  SSA_BOOL_XOR,
  SSA_BOOL_EQ,
  SSA_BOOL_IF,
  SSA_COMBINE_U64, /* lo + 2^32 * hi */
  SSA_ISZERO_INV,  /* a = d; witness = (d == 0 ? 0 : inv(d)) */
  SSA_ISZERO_EQ,   /* a = d, b = inv; d*inv + eq = 1, d*eq = 0 */
  SSA_U64_CARRY,   /* a = al, b = bl; carry = (al + bl) >> 32 */
  SSA_U64_LO,      /* a = al, b = bl, c = carry; lo = al + bl - 2^32 * carry */
  SSA_U64_HI       /* a = ah, b = bh, c = carry; hi = ah + bh + carry */
} SsaOp;

typedef struct {
  SsaOp op;
  CirVal val;
  uint32_t a;
  uint32_t b;
  uint32_t c;
  uint32_t pub_idx;
  uint32_t range_bits; /* 0, 32, or 64 */
  int is_bool;
} SsaWire;

typedef struct {
  uint32_t lhs;
  uint32_t rhs;
} SsaEq;

typedef struct {
  WireType kind;
  int is_public;
  int is_u64_pair;
  uint32_t w0;
  uint32_t w1;
  int has_inv;
  uint32_t inv_wire;
  int used;
} BinderInfo;

typedef struct {
  int is_u64_pair;
  uint32_t w0;
  uint32_t w1;
} Lowered;

typedef struct {
  Machine *m;
  const char *name;
  CirField field;
  CirMode mode;
  SsaWire *wires;
  uint32_t wire_count;
  uint32_t wire_cap;
  SsaEq *eqs;
  uint32_t eq_count;
  uint32_t eq_cap;
  BinderInfo binders[CIR_BINDERS_MAX];
  uint32_t binder_count;
  CirVal pubs[CIR_BINDERS_MAX];
  uint32_t pub_count;
  uint32_t depth;
} SsaGraph;

static int ssa_oom(SsaGraph *g) {
  return diag_fail(g->m->diag, "OOM", g->name, "out of memory");
}

static Op expected_field_op(CirField field) {
  switch (field) {
    case CIR_FIELD_BN254:
      return OP_FIELD_BN254;
    case CIR_FIELD_GOLDILOCKS:
      return OP_FIELD_GOLDILOCKS;
  }
  return OP_FIELD_BN254;
}

static const char *field_label(CirField field) {
  switch (field) {
    case CIR_FIELD_BN254:
      return "BN254";
    case CIR_FIELD_GOLDILOCKS:
      return "Goldilocks";
  }
  return "BN254";
}

static const char *mode_flag(CirMode mode) {
  switch (mode) {
    case CIR_MODE_PLONKISH:
      return "--plonkish";
    case CIR_MODE_AIR:
      return "--air";
  }
  return "--plonkish";
}

static int check_field_id_val(SsaGraph *g, const Value *pid) {
  Op want = expected_field_op(g->field);
  if (val_is(pid, want))
    return 1;
  if (val_is(pid, OP_FIELD_BN254) || val_is(pid, OP_FIELD_GOLDILOCKS)) {
    const char *got = val_is(pid, OP_FIELD_BN254) ? "BN254" : "Goldilocks";
    return diag_fail(g->m->diag, "CIRCUIT_FIELD", g->name, "%s requires %s, found %s", mode_flag(g->mode), field_label(g->field), got);
  }
  return diag_fail(g->m->diag, "CIRCUIT_FIELD", g->name, "%s requires a concrete %s field id", mode_flag(g->mode), field_label(g->field));
}

static int ssa_add_wire(SsaGraph *g, const SsaWire *w, uint32_t *out) {
  if (g->wire_count >= CIR_MAX_WIRES)
    return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "circuit exceeds %u wires", CIR_MAX_WIRES);
  if (g->wire_count == g->wire_cap) {
    uint32_t ncap = g->wire_cap == 0u ? 64u : g->wire_cap * 2u;
    SsaWire *nw;
    if (ncap > CIR_MAX_WIRES)
      ncap = CIR_MAX_WIRES;
    nw = arena_alloc(g->m->arena, (size_t)ncap * sizeof *nw);
    if (nw == NULL)
      return ssa_oom(g);
    if (g->wire_count != 0u)
      memcpy(nw, g->wires, (size_t)g->wire_count * sizeof *nw);
    g->wires = nw;
    g->wire_cap = ncap;
  }
  g->wires[g->wire_count] = *w;
  *out = g->wire_count++;
  return 1;
}

static int ssa_add_eq(SsaGraph *g, uint32_t lhs, uint32_t rhs) {
  if (g->eq_count == g->eq_cap) {
    uint32_t ncap = g->eq_cap == 0u ? 16u : g->eq_cap * 2u;
    SsaEq *ne = arena_alloc(g->m->arena, (size_t)ncap * sizeof *ne);
    if (ne == NULL)
      return ssa_oom(g);
    if (g->eq_count != 0u)
      memcpy(ne, g->eqs, (size_t)g->eq_count * sizeof *ne);
    g->eqs = ne;
    g->eq_cap = ncap;
  }
  g->eqs[g->eq_count].lhs = lhs;
  g->eqs[g->eq_count].rhs = rhs;
  g->eq_count++;
  return 1;
}

static int ssa_const(SsaGraph *g, CirVal val, uint32_t *out) {
  uint32_t i;
  SsaWire w;
  for (i = 0; i < g->wire_count; i++) {
    if (g->wires[i].op == SSA_CONST && cir_val_eq(&g->wires[i].val, &val)) {
      *out = i;
      return 1;
    }
  }
  memset(&w, 0, sizeof w);
  w.op = SSA_CONST;
  w.val = val;
  return ssa_add_wire(g, &w, out);
}

static int ssa_emit_inv(SsaGraph *g, uint32_t x, uint32_t *out) {
  SsaWire w;
  memset(&w, 0, sizeof w);
  w.op = SSA_INV;
  w.a = x;
  if (!cir_val_inv(g->field, &w.val, &g->wires[x].val))
    return diag_fail(g->m->diag, "CIRCUIT_UNSAT", g->name, "fInv witness is zero");
  return ssa_add_wire(g, &w, out);
}

static int ssa_emit_iszero(SsaGraph *g, uint32_t x, uint32_t y, uint32_t *out) {
  SsaWire wd, wi, we;
  uint32_t d_id = 0u, inv_id = 0u;
  memset(&wd, 0, sizeof wd);
  wd.op = SSA_SUB;
  wd.a = x;
  wd.b = y;
  cir_val_sub(g->field, &wd.val, &g->wires[x].val, &g->wires[y].val);
  if (!ssa_add_wire(g, &wd, &d_id))
    return 0;
  memset(&wi, 0, sizeof wi);
  wi.op = SSA_ISZERO_INV;
  wi.a = d_id;
  if (cir_val_is_zero(&wd.val))
    wi.val = cir_val_zero();
  else if (!cir_val_inv(g->field, &wi.val, &wd.val))
    return diag_fail(g->m->diag, "CIRCUIT_UNSAT", g->name, "IsZero inverse failed");
  if (!ssa_add_wire(g, &wi, &inv_id))
    return 0;
  memset(&we, 0, sizeof we);
  we.op = SSA_ISZERO_EQ;
  we.a = d_id;
  we.b = inv_id;
  we.val = cir_val_is_zero(&wd.val) ? cir_val_one() : cir_val_zero();
  return ssa_add_wire(g, &we, out);
}

static int extract_f_val(SsaGraph *g, const Value *v, CirVal *out) {
  CirVal r;
  uint32_t i;
  if (!val_is(v, OP_F_VAL) || v->argc != 5u)
    return diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "expected a closed canonical field element");
  if (!check_field_id_val(g, v->args[0]))
    return 0;
  for (i = 0; i < 4u; i++) {
    if (v->args[1u + i]->kind != VAL_NAT)
      return diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "non-canonical field element word");
    r.w[i] = v->args[1u + i]->nat;
  }
  if (!cir_val_canonical(g->field, &r))
    return diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "field element is not canonical");
  *out = r;
  return 1;
}

static const Value *bind_input(SsaGraph *g, const Value *ty, const Value *val, int is_public) {
  BinderInfo *bi;
  SsaWire w;
  uint32_t b_idx;
  if (ty == NULL || val == NULL)
    return NULL;
  if (val_is(ty, OP_PROD) && ty->argc == 2u) {
    const Value *sa, *sb;
    if (!val_is(val, OP_PAIR) || val->argc != 2u) {
      diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "expected a closed pair value");
      return NULL;
    }
    sa = bind_input(g, ty->args[0], val->args[0], is_public);
    sb = sa == NULL ? NULL : bind_input(g, ty->args[1], val->args[1], is_public);
    return sb == NULL ? NULL : val_make(g->m, OP_PAIR, 0, 2, sa, sb, NULL);
  }
  if (g->binder_count >= CIR_BINDERS_MAX) {
    diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "entry exceeds %u scalar binders", CIR_BINDERS_MAX);
    return NULL;
  }
  b_idx = g->binder_count;
  bi = &g->binders[b_idx];
  memset(bi, 0, sizeof *bi);
  bi->is_public = is_public;
  memset(&w, 0, sizeof w);
  w.op = is_public ? SSA_PUB : SSA_WIT;

  if (val_is(ty, OP_F) && ty->argc == 1u) {
    if (!check_field_id_val(g, ty->args[0]) || !extract_f_val(g, val, &w.val))
      return NULL;
    bi->kind = WTY_FIELD;
  } else if (val_is(ty, OP_NONZERO) && ty->argc == 1u && val_is(ty->args[0], OP_F) && ty->args[0]->argc == 1u) {
    if (!check_field_id_val(g, ty->args[0]->args[0]) || !extract_f_val(g, val, &w.val))
      return NULL;
    if (cir_val_is_zero(&w.val)) {
      diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "NonZero field element is zero");
      return NULL;
    }
    bi->kind = WTY_NONZERO;
  } else if (val_is(ty, OP_BOOL)) {
    if (val_is(val, OP_TRUE))
      w.val = cir_val_one();
    else if (val_is(val, OP_FALSE))
      w.val = cir_val_zero();
    else {
      diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "expected a closed Bool value");
      return NULL;
    }
    bi->kind = WTY_BOOL;
    w.is_bool = 1;
  } else if (val_is(ty, OP_U32)) {
    if (val->kind != VAL_NAT || val->nat > UINT32_MAX) {
      diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "expected a closed U32 value");
      return NULL;
    }
    w.val = cir_val_u64(g->field, val->nat);
    bi->kind = WTY_U32;
    w.range_bits = 32u;
  } else if (val_is(ty, OP_U64)) {
    uint64_t u;
    if (val->kind != VAL_NAT) {
      diag_fail(g->m->diag, "CIRCUIT_ENTRY", g->name, "expected a closed U64 value");
      return NULL;
    }
    u = val->nat;
    bi->kind = WTY_U64;
    if (g->field == CIR_FIELD_GOLDILOCKS) {
      SsaWire whi;
      memset(&whi, 0, sizeof whi);
      bi->is_u64_pair = 1;
      w.val = cir_val_u64(g->field, u & 0xffffffffu);
      w.range_bits = 32u;
      if (is_public) {
        if (g->pub_count + 2u > CIR_BINDERS_MAX) {
          diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "too many public scalars");
          return NULL;
        }
        w.pub_idx = g->pub_count;
        g->pubs[g->pub_count++] = w.val;
      }
      if (!ssa_add_wire(g, &w, &bi->w0))
        return NULL;
      whi.op = is_public ? SSA_PUB : SSA_WIT;
      whi.val = cir_val_u64(g->field, u >> 32);
      whi.range_bits = 32u;
      if (is_public) {
        whi.pub_idx = g->pub_count;
        g->pubs[g->pub_count++] = whi.val;
      }
      if (!ssa_add_wire(g, &whi, &bi->w1))
        return NULL;
      g->binder_count++;
      return val_var(g->m, b_idx);
    }
    w.val = cir_val_u64(g->field, u);
    w.range_bits = 64u;
  } else {
    diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "unsupported circuit entry type");
    return NULL;
  }

  if (is_public) {
    if (g->pub_count >= CIR_BINDERS_MAX) {
      diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "too many public scalars");
      return NULL;
    }
    w.pub_idx = g->pub_count;
    g->pubs[g->pub_count++] = w.val;
  }
  if (!ssa_add_wire(g, &w, &bi->w0))
    return NULL;
  if (bi->kind == WTY_NONZERO) {
    if (!ssa_emit_inv(g, bi->w0, &bi->inv_wire))
      return NULL;
    bi->has_inv = 1;
  }
  g->binder_count++;
  return val_var(g->m, b_idx);
}

static int lower_val(SsaGraph *g, const Value *v, int want_u64, Lowered *out) {
  Lowered r;
  memset(&r, 0, sizeof r);
  if (v == NULL)
    return g->m->diag->set ? 0 : ssa_oom(g);
  if (g->depth >= CIR_LOWER_DEPTH_MAX)
    return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "relation exceeds depth %u", CIR_LOWER_DEPTH_MAX);
  switch (v->kind) {
    case VAL_VAR:
      if (v->nat >= g->binder_count)
        return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "unbound variable in relation");
      g->binders[v->nat].used = 1;
      r.is_u64_pair = g->binders[v->nat].is_u64_pair;
      r.w0 = g->binders[v->nat].w0;
      r.w1 = g->binders[v->nat].w1;
      *out = r;
      return 1;
    case VAL_NAT:
      if (want_u64 && g->field == CIR_FIELD_GOLDILOCKS) {
        r.is_u64_pair = 1;
        if (!ssa_const(g, cir_val_u64(g->field, v->nat & 0xffffffffu), &r.w0))
          return 0;
        if (!ssa_const(g, cir_val_u64(g->field, v->nat >> 32), &r.w1))
          return 0;
        *out = r;
        return 1;
      }
      if (!ssa_const(g, cir_val_u64(g->field, v->nat), &r.w0))
        return 0;
      *out = r;
      return 1;
    case VAL_OP:
      if (val_is(v, OP_F_VAL)) {
        CirVal cv;
        if (!extract_f_val(g, v, &cv))
          return 0;
        if (!ssa_const(g, cv, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if ((val_is(v, OP_F_ZERO) || val_is(v, OP_F_ONE)) && v->argc == 1u) {
        if (!check_field_id_val(g, v->args[0]))
          return 0;
        if (!ssa_const(g, val_is(v, OP_F_ONE) ? cir_val_one() : cir_val_zero(), &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (val_is(v, OP_TRUE) || val_is(v, OP_FALSE)) {
        if (!ssa_const(g, val_is(v, OP_TRUE) ? cir_val_one() : cir_val_zero(), &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "unsupported value '%s' in relation", op_name(g->m, v->op, v->inst, v->field));
    case VAL_STUCK: {
      Op op = v->op;
      Lowered lx, ly, lz;
      SsaWire w;
      memset(&w, 0, sizeof w);
      g->depth++;
      if (op == OP_NONZERO_VALUE && v->argc == 1u) {
        int ok = lower_val(g, v->args[0], 0, out);
        g->depth--;
        return ok;
      }
      if ((op == OP_F_ADD || op == OP_F_SUB || op == OP_F_MUL) && v->argc == 3u) {
        if (!check_field_id_val(g, v->args[0]) || !lower_val(g, v->args[1], 0, &lx) || !lower_val(g, v->args[2], 0, &ly)) {
          g->depth--;
          return 0;
        }
        w.a = lx.w0;
        w.b = ly.w0;
        if (op == OP_F_ADD) {
          w.op = SSA_ADD;
          cir_val_add(g->field, &w.val, &g->wires[w.a].val, &g->wires[w.b].val);
        } else if (op == OP_F_SUB) {
          w.op = SSA_SUB;
          cir_val_sub(g->field, &w.val, &g->wires[w.a].val, &g->wires[w.b].val);
        } else {
          w.op = SSA_MUL;
          cir_val_mul(g->field, &w.val, &g->wires[w.a].val, &g->wires[w.b].val);
        }
        g->depth--;
        if (!ssa_add_wire(g, &w, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_F_NEG && v->argc == 2u) {
        if (!check_field_id_val(g, v->args[0]) || !lower_val(g, v->args[1], 0, &lx)) {
          g->depth--;
          return 0;
        }
        w.op = SSA_NEG;
        w.a = lx.w0;
        cir_val_neg(g->field, &w.val, &g->wires[w.a].val);
        g->depth--;
        if (!ssa_add_wire(g, &w, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_F_INV && v->argc == 2u) {
        if (!check_field_id_val(g, v->args[0])) {
          g->depth--;
          return 0;
        }
        if (v->args[1]->kind == VAL_VAR && v->args[1]->nat < g->binder_count && g->binders[v->args[1]->nat].has_inv) {
          g->binders[v->args[1]->nat].used = 1;
          r.w0 = g->binders[v->args[1]->nat].inv_wire;
          g->depth--;
          *out = r;
          return 1;
        }
        if (!lower_val(g, v->args[1], 0, &lx)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (!ssa_emit_inv(g, lx.w0, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_F_FROM_U64 && v->argc == 2u) {
        if (!check_field_id_val(g, v->args[0]) || !lower_val(g, v->args[1], 1, &lx)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (!lx.is_u64_pair) {
          *out = lx;
          return 1;
        }
        if (g->wires[lx.w1].op == SSA_CONST && cir_val_is_zero(&g->wires[lx.w1].val)) {
          r.w0 = lx.w0;
          *out = r;
          return 1;
        }
        {
          CirVal shift = cir_val_u64(g->field, CIR_SHIFT32);
          CirVal prod;
          w.op = SSA_COMBINE_U64;
          w.a = lx.w0;
          w.b = lx.w1;
          cir_val_mul(g->field, &prod, &shift, &g->wires[lx.w1].val);
          cir_val_add(g->field, &w.val, &g->wires[lx.w0].val, &prod);
          if (!ssa_add_wire(g, &w, &r.w0))
            return 0;
          *out = r;
          return 1;
        }
      }
      if (op == OP_U32_TO_U64 && v->argc == 1u) {
        if (!lower_val(g, v->args[0], 0, &lx)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (g->field == CIR_FIELD_GOLDILOCKS) {
          r.is_u64_pair = 1;
          r.w0 = lx.w0;
          if (!ssa_const(g, cir_val_zero(), &r.w1))
            return 0;
          *out = r;
          return 1;
        }
        *out = lx;
        return 1;
      }
      if (op == OP_BOOL_NOT && v->argc == 1u) {
        CirVal one = cir_val_one();
        if (!lower_val(g, v->args[0], 0, &lx)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        w.op = SSA_BOOL_NOT;
        w.a = lx.w0;
        cir_val_sub(g->field, &w.val, &one, &g->wires[w.a].val);
        if (!ssa_add_wire(g, &w, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if ((op == OP_BOOL_AND || op == OP_BOOL_OR || op == OP_BOOL_XOR || op == OP_BOOL_EQ) && v->argc == 2u) {
        uint64_t ba, bb, br;
        if (!lower_val(g, v->args[0], 0, &lx) || !lower_val(g, v->args[1], 0, &ly)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        w.a = lx.w0;
        w.b = ly.w0;
        ba = cir_val_is_zero(&g->wires[w.a].val) ? 0u : 1u;
        bb = cir_val_is_zero(&g->wires[w.b].val) ? 0u : 1u;
        if (op == OP_BOOL_AND) {
          w.op = SSA_BOOL_AND;
          br = ba & bb;
        } else if (op == OP_BOOL_OR) {
          w.op = SSA_BOOL_OR;
          br = ba | bb;
        } else if (op == OP_BOOL_XOR) {
          w.op = SSA_BOOL_XOR;
          br = ba ^ bb;
        } else {
          w.op = SSA_BOOL_EQ;
          br = ba == bb ? 1u : 0u;
        }
        w.val = br ? cir_val_one() : cir_val_zero();
        if (!ssa_add_wire(g, &w, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_BOOL_IF && v->argc == 3u) {
        int cond;
        if (!lower_val(g, v->args[0], 0, &lx) || !lower_val(g, v->args[1], want_u64, &ly) || !lower_val(g, v->args[2], want_u64, &lz)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        cond = !cir_val_is_zero(&g->wires[lx.w0].val);
        if (ly.is_u64_pair || lz.is_u64_pair) {
          SsaWire w0, w1;
          if (!ly.is_u64_pair || !lz.is_u64_pair)
            return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "mismatched boolIf branch widths");
          memset(&w0, 0, sizeof w0);
          w0.op = SSA_BOOL_IF;
          w0.a = lx.w0;
          w0.b = ly.w0;
          w0.c = lz.w0;
          w0.val = cond ? g->wires[ly.w0].val : g->wires[lz.w0].val;
          memset(&w1, 0, sizeof w1);
          w1.op = SSA_BOOL_IF;
          w1.a = lx.w0;
          w1.b = ly.w1;
          w1.c = lz.w1;
          w1.val = cond ? g->wires[ly.w1].val : g->wires[lz.w1].val;
          r.is_u64_pair = 1;
          if (!ssa_add_wire(g, &w0, &r.w0) || !ssa_add_wire(g, &w1, &r.w1))
            return 0;
          *out = r;
          return 1;
        }
        w.op = SSA_BOOL_IF;
        w.a = lx.w0;
        w.b = ly.w0;
        w.c = lz.w0;
        w.val = cond ? g->wires[ly.w0].val : g->wires[lz.w0].val;
        if (!ssa_add_wire(g, &w, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_F_EQ && v->argc == 3u) {
        if (!check_field_id_val(g, v->args[0]) || !lower_val(g, v->args[1], 0, &lx) || !lower_val(g, v->args[2], 0, &ly)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (!ssa_emit_iszero(g, lx.w0, ly.w0, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_U32_EQ && v->argc == 2u) {
        if (!lower_val(g, v->args[0], 0, &lx) || !lower_val(g, v->args[1], 0, &ly)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (!ssa_emit_iszero(g, lx.w0, ly.w0, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_U64_EQ && v->argc == 2u) {
        if (!lower_val(g, v->args[0], 1, &lx) || !lower_val(g, v->args[1], 1, &ly)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (!lx.is_u64_pair) {
          if (!ssa_emit_iszero(g, lx.w0, ly.w0, &r.w0))
            return 0;
          *out = r;
          return 1;
        }
        {
          uint32_t e0 = 0u, e1 = 0u;
          if (!ssa_emit_iszero(g, lx.w0, ly.w0, &e0) || !ssa_emit_iszero(g, lx.w1, ly.w1, &e1))
            return 0;
          w.op = SSA_BOOL_AND;
          w.a = e0;
          w.b = e1;
          w.val = (!cir_val_is_zero(&g->wires[e0].val) && !cir_val_is_zero(&g->wires[e1].val)) ? cir_val_one() : cir_val_zero();
          if (!ssa_add_wire(g, &w, &r.w0))
            return 0;
          *out = r;
          return 1;
        }
      }
      if ((op == OP_U32_ADD || op == OP_U32_MUL) && v->argc == 3u) {
        if (!lower_val(g, v->args[0], 0, &lx) || !lower_val(g, v->args[1], 0, &ly)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        w.a = lx.w0;
        w.b = ly.w0;
        w.range_bits = 32u;
        if (op == OP_U32_ADD) {
          w.op = SSA_ADD;
          cir_val_add(g->field, &w.val, &g->wires[w.a].val, &g->wires[w.b].val);
        } else {
          w.op = SSA_MUL;
          cir_val_mul(g->field, &w.val, &g->wires[w.a].val, &g->wires[w.b].val);
        }
        if (!ssa_add_wire(g, &w, &r.w0))
          return 0;
        *out = r;
        return 1;
      }
      if (op == OP_U64_ADD && v->argc == 3u) {
        if (!lower_val(g, v->args[0], 1, &lx) || !lower_val(g, v->args[1], 1, &ly)) {
          g->depth--;
          return 0;
        }
        g->depth--;
        if (!lx.is_u64_pair) {
          w.op = SSA_ADD;
          w.a = lx.w0;
          w.b = ly.w0;
          w.range_bits = 64u;
          cir_val_add(g->field, &w.val, &g->wires[w.a].val, &g->wires[w.b].val);
          if (!ssa_add_wire(g, &w, &r.w0))
            return 0;
          *out = r;
          return 1;
        }
        {
          uint64_t al = g->wires[lx.w0].val.w[0];
          uint64_t ah = g->wires[lx.w1].val.w[0];
          uint64_t bl = g->wires[ly.w0].val.w[0];
          uint64_t bh = g->wires[ly.w1].val.w[0];
          uint64_t sum_lo = al + bl;
          uint64_t carry = sum_lo >> 32;
          SsaWire wc, wl, wh;
          uint32_t c_id = 0u;
          memset(&wc, 0, sizeof wc);
          wc.op = SSA_U64_CARRY;
          wc.a = lx.w0;
          wc.b = ly.w0;
          wc.is_bool = 1;
          wc.val = cir_val_u64(g->field, carry);
          if (!ssa_add_wire(g, &wc, &c_id))
            return 0;
          memset(&wl, 0, sizeof wl);
          wl.op = SSA_U64_LO;
          wl.a = lx.w0;
          wl.b = ly.w0;
          wl.c = c_id;
          wl.range_bits = 32u;
          wl.val = cir_val_u64(g->field, sum_lo & 0xffffffffu);
          memset(&wh, 0, sizeof wh);
          wh.op = SSA_U64_HI;
          wh.a = lx.w1;
          wh.b = ly.w1;
          wh.c = c_id;
          wh.range_bits = 32u;
          wh.val = cir_val_u64(g->field, ah + bh + carry);
          r.is_u64_pair = 1;
          if (!ssa_add_wire(g, &wl, &r.w0) || !ssa_add_wire(g, &wh, &r.w1))
            return 0;
          *out = r;
          return 1;
        }
      }
      g->depth--;
      return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "unsupported operation '%s' in relation", op_name(g->m, v->op, v->inst, v->field));
    }
    case VAL_TIME:
    case VAL_WORD:
    case VAL_UNIV:
    case VAL_LAM:
    case VAL_PI:
    case VAL_SIGMA:
    case VAL_APP:
    case VAL_PLAM:
    case VAL_PATHP:
    case VAL_IVAL:
    case VAL_PAPP:
      break;
  }
  return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "unsupported term shape in relation");
}

static int lower_path_eq(SsaGraph *g, const Value *ty, const Value *lhs, const Value *rhs) {
  Lowered ll, lr;
  if (ty == NULL)
    return 0;
  if (val_is(ty, OP_PROD) && ty->argc == 2u) {
    if (!val_is(lhs, OP_PAIR) || lhs->argc != 2u || !val_is(rhs, OP_PAIR) || rhs->argc != 2u)
      return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "Path on Prod needs pair ends");
    return lower_path_eq(g, ty->args[0], lhs->args[0], rhs->args[0]) && lower_path_eq(g, ty->args[1], lhs->args[1], rhs->args[1]);
  }
  if (val_is(ty, OP_F) && ty->argc == 1u) {
    if (!check_field_id_val(g, ty->args[0]))
      return 0;
    if (!lower_val(g, lhs, 0, &ll) || !lower_val(g, rhs, 0, &lr))
      return 0;
    return ssa_add_eq(g, ll.w0, lr.w0);
  }
  if (val_is(ty, OP_NONZERO) && ty->argc == 1u && val_is(ty->args[0], OP_F) && ty->args[0]->argc == 1u) {
    if (!check_field_id_val(g, ty->args[0]->args[0]))
      return 0;
    if (!lower_val(g, lhs, 0, &ll) || !lower_val(g, rhs, 0, &lr))
      return 0;
    return ssa_add_eq(g, ll.w0, lr.w0);
  }
  if (val_is(ty, OP_BOOL) || val_is(ty, OP_U32)) {
    if (!lower_val(g, lhs, 0, &ll) || !lower_val(g, rhs, 0, &lr))
      return 0;
    return ssa_add_eq(g, ll.w0, lr.w0);
  }
  if (val_is(ty, OP_U64)) {
    if (!lower_val(g, lhs, 1, &ll) || !lower_val(g, rhs, 1, &lr))
      return 0;
    if (!ssa_add_eq(g, ll.w0, lr.w0))
      return 0;
    if (ll.is_u64_pair)
      return ssa_add_eq(g, ll.w1, lr.w1);
    return 1;
  }
  return diag_fail(g->m->diag, "CIRCUIT_LOWER", g->name, "unsupported Path element type in relation");
}

/* ---- 5. PLONKish (BN254) materializer ---- */

enum {
  PL_ADV_A = 0,
  PL_ADV_B = 1,
  PL_ADV_C = 2,
  PL_ADV_COUNT = 3
};

enum {
  PL_FIX_QL = 0,
  PL_FIX_QR = 1,
  PL_FIX_QM = 2,
  PL_FIX_QC = 3,
  PL_FIX_QO = 4,
  PL_FIX_QBIT = 5,
  PL_FIX_QINIT = 6,
  PL_FIX_QSTEP = 7,
  PL_FIX_COUNT = 8
};

static const char *const PL_ADV_NAMES[PL_ADV_COUNT] = {"a", "b", "c"};
static const char *const PL_FIX_NAMES[PL_FIX_COUNT] = {"ql", "qr", "qm", "qc", "qo", "qbit", "qinit", "qstep"};

typedef struct {
  CirVal adv[PL_ADV_COUNT];
  CirVal fix[PL_FIX_COUNT];
  uint8_t active[PL_ADV_COUNT];
} PlRow;

typedef struct {
  Arena *arena;
  Diag *diag;
  const char *name;
  CirField field;
  PlRow *rows;
  uint32_t row_count;
  uint32_t row_cap;
  CirCopy *copies;
  uint32_t copy_count;
  uint32_t copy_cap;
} PlBuild;

static int pl_add_row(PlBuild *pb, const PlRow *row, uint32_t *out) {
  if (pb->row_count + CIR_PLONKISH_BLINDING >= CIR_MAX_ROWS)
    return diag_fail(pb->diag, "CIRCUIT_LOWER", pb->name, "PLONKish circuit exceeds %u rows", CIR_MAX_ROWS);
  if (pb->row_count == pb->row_cap) {
    uint32_t ncap = pb->row_cap == 0u ? 64u : pb->row_cap * 2u;
    PlRow *nr = arena_alloc(pb->arena, (size_t)ncap * sizeof *nr);
    if (nr == NULL)
      return diag_fail(pb->diag, "OOM", pb->name, "out of memory");
    if (pb->row_count != 0u)
      memcpy(nr, pb->rows, (size_t)pb->row_count * sizeof *nr);
    pb->rows = nr;
    pb->row_cap = ncap;
  }
  pb->rows[pb->row_count] = *row;
  *out = pb->row_count++;
  return 1;
}

static int pl_add_copy(PlBuild *pb, CirCell a, CirCell b) {
  if (a.kind == b.kind && a.col == b.col && a.row == b.row)
    return 1;
  if (pb->copy_count == pb->copy_cap) {
    uint32_t ncap = pb->copy_cap == 0u ? 64u : pb->copy_cap * 2u;
    CirCopy *nc = arena_alloc(pb->arena, (size_t)ncap * sizeof *nc);
    if (nc == NULL)
      return diag_fail(pb->diag, "OOM", pb->name, "out of memory");
    if (pb->copy_count != 0u)
      memcpy(nc, pb->copies, (size_t)pb->copy_count * sizeof *nc);
    pb->copies = nc;
    pb->copy_cap = ncap;
  }
  pb->copies[pb->copy_count].a = a;
  pb->copies[pb->copy_count].b = b;
  pb->copy_count++;
  return 1;
}

static CirCell mk_cell(CirColKind kind, uint32_t col, uint32_t row) {
  CirCell c;
  c.kind = kind;
  c.col = col;
  c.row = row;
  return c;
}

static int pl_emit_range(PlBuild *pb, CirCell target, const CirVal *val, uint32_t bits) {
  uint64_t u;
  uint64_t acc = 0u;
  uint32_t t;
  uint32_t last_row = 0u;
  if (val->w[1] != 0u || val->w[2] != 0u || val->w[3] != 0u)
    return diag_fail(pb->diag, "CIRCUIT_UNSAT", pb->name, "range value does not fit in %u bits", bits);
  u = val->w[0];
  if (bits == 32u && u > UINT32_MAX)
    return diag_fail(pb->diag, "CIRCUIT_UNSAT", pb->name, "range value exceeds 32 bits");
  for (t = 0; t < bits; t++) {
    PlRow r;
    uint32_t idx = 0u;
    uint64_t bit = (u >> (bits - 1u - t)) & 1u;
    acc = (t == 0u) ? bit : ((acc << 1) | bit);
    memset(&r, 0, sizeof r);
    r.adv[PL_ADV_A] = bit ? cir_val_one() : cir_val_zero();
    r.adv[PL_ADV_C] = cir_val_u64(pb->field, acc);
    r.fix[PL_FIX_QBIT] = cir_val_one();
    if (t == 0u)
      r.fix[PL_FIX_QINIT] = cir_val_one();
    if (t + 1u < bits)
      r.fix[PL_FIX_QSTEP] = cir_val_one();
    r.active[PL_ADV_A] = 1u;
    r.active[PL_ADV_C] = 1u;
    if (!pl_add_row(pb, &r, &idx))
      return 0;
    last_row = idx;
  }
  return pl_add_copy(pb, mk_cell(CIR_COL_ADVICE, PL_ADV_C, last_row), target);
}

static int pl_check_constrained(const PlBuild *pb, const CirCircuit *c) {
  uint8_t *copied = arena_alloc(pb->arena, (size_t)PL_ADV_COUNT * pb->row_count + 1u);
  uint32_t i, r, col;
  if (copied == NULL)
    return diag_fail(pb->diag, "OOM", pb->name, "out of memory");
  for (i = 0; i < c->copy_count; i++) {
    const CirCopy *cp = &c->copies[i];
    if (cp->a.kind == CIR_COL_ADVICE && cp->a.row < pb->row_count)
      copied[cp->a.col * pb->row_count + cp->a.row] = 1u;
    if (cp->b.kind == CIR_COL_ADVICE && cp->b.row < pb->row_count)
      copied[cp->b.col * pb->row_count + cp->b.row] = 1u;
  }
  for (r = 0; r < pb->row_count; r++) {
    const PlRow *row = &pb->rows[r];
    for (col = 0; col < PL_ADV_COUNT; col++) {
      int in_gate = 0;
      if (!row->active[col])
        continue;
      if (copied[col * pb->row_count + r])
        continue;
      if (col == PL_ADV_A) {
        in_gate = !cir_val_is_zero(&row->fix[PL_FIX_QL]) || !cir_val_is_zero(&row->fix[PL_FIX_QM]) || !cir_val_is_zero(&row->fix[PL_FIX_QBIT]) || !cir_val_is_zero(&row->fix[PL_FIX_QINIT]) || (r > 0u && !cir_val_is_zero(&pb->rows[r - 1u].fix[PL_FIX_QSTEP]));
      } else if (col == PL_ADV_B) {
        in_gate = !cir_val_is_zero(&row->fix[PL_FIX_QR]) || !cir_val_is_zero(&row->fix[PL_FIX_QM]);
      } else {
        in_gate = !cir_val_is_zero(&row->fix[PL_FIX_QO]) || !cir_val_is_zero(&row->fix[PL_FIX_QINIT]) || !cir_val_is_zero(&row->fix[PL_FIX_QSTEP]) || (r > 0u && !cir_val_is_zero(&pb->rows[r - 1u].fix[PL_FIX_QSTEP]));
      }
      if (!in_gate)
        return diag_fail(pb->diag, "CIRCUIT_UNCONSTRAINED", pb->name, "advice cell (%u, %u) is in no constraint", col, r);
    }
  }
  return 1;
}

static int materialize_plonkish(const SsaGraph *g, CirCircuit *out) {
  PlBuild pb;
  CirCell *cells;
  CirVal one = cir_val_one();
  CirVal neg1, two, neg2;
  uint32_t i, col, row, k, nrows;
  CirGate *gates;
  const CirExpr **p0, **p1, **p2, **p3;
  const CirExpr *ea, *eb, *ec, *eql, *eqr, *eqm, *eqc, *eqo, *eqbit, *eqinit, *eqstep;

  memset(&pb, 0, sizeof pb);
  pb.arena = g->m->arena;
  pb.diag = g->m->diag;
  pb.name = g->name;
  pb.field = g->field;
  cir_val_neg(g->field, &neg1, &one);
  two = cir_val_u64(g->field, 2u);
  cir_val_neg(g->field, &neg2, &two);

  cells = arena_alloc(pb.arena, ((size_t)g->wire_count + 1u) * sizeof *cells);
  if (cells == NULL)
    return diag_fail(pb.diag, "OOM", pb.name, "out of memory");

  for (i = 0; i < g->wire_count; i++) {
    const SsaWire *w = &g->wires[i];
    PlRow r;
    uint32_t idx = 0u;
    memset(&r, 0, sizeof r);
    switch (w->op) {
      case SSA_PUB:
        r.adv[PL_ADV_A] = w->val;
        r.active[PL_ADV_A] = 1u;
        if (w->is_bool)
          r.fix[PL_FIX_QBIT] = one;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx);
        if (!pl_add_copy(&pb, mk_cell(CIR_COL_INSTANCE, 0u, w->pub_idx), cells[i]))
          return 0;
        break;
      case SSA_WIT:
        r.adv[PL_ADV_A] = w->val;
        r.active[PL_ADV_A] = 1u;
        if (w->is_bool)
          r.fix[PL_FIX_QBIT] = one;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx);
        break;
      case SSA_CONST:
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QC] = w->val;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_ADD:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = one;
        r.fix[PL_FIX_QR] = one;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_SUB:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = one;
        r.fix[PL_FIX_QR] = neg1;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_MUL:
      case SSA_BOOL_AND:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QM] = one;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_NEG:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = neg1;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_INV:
        /* qm*a*b + qc = 0 with qm = 1, qc = -1 => x * v = 1; output wire is b. */
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = w->val;
        r.fix[PL_FIX_QM] = one;
        r.fix[PL_FIX_QC] = neg1;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx);
        break;
      case SSA_BOOL_NOT:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = neg1;
        r.fix[PL_FIX_QC] = one;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_BOOL_OR:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = one;
        r.fix[PL_FIX_QR] = one;
        r.fix[PL_FIX_QM] = neg1;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_BOOL_XOR:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = one;
        r.fix[PL_FIX_QR] = one;
        r.fix[PL_FIX_QM] = neg2;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_BOOL_EQ:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = neg1;
        r.fix[PL_FIX_QR] = neg1;
        r.fix[PL_FIX_QM] = two;
        r.fix[PL_FIX_QC] = one;
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_BOOL_IF: {
        PlRow r1, r2, r3;
        uint32_t i1 = 0u, i2 = 0u, i3 = 0u;
        CirVal diff, prod;
        cir_val_sub(g->field, &diff, &g->wires[w->b].val, &g->wires[w->c].val);
        cir_val_mul(g->field, &prod, &g->wires[w->a].val, &diff);
        memset(&r1, 0, sizeof r1);
        r1.adv[PL_ADV_A] = g->wires[w->b].val;
        r1.adv[PL_ADV_B] = g->wires[w->c].val;
        r1.adv[PL_ADV_C] = diff;
        r1.fix[PL_FIX_QL] = one;
        r1.fix[PL_FIX_QR] = neg1;
        r1.fix[PL_FIX_QO] = one;
        r1.active[PL_ADV_A] = r1.active[PL_ADV_B] = r1.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r1, &i1))
          return 0;
        if (!pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_A, i1)) || !pl_add_copy(&pb, cells[w->c], mk_cell(CIR_COL_ADVICE, PL_ADV_B, i1)))
          return 0;
        memset(&r2, 0, sizeof r2);
        r2.adv[PL_ADV_A] = g->wires[w->a].val;
        r2.adv[PL_ADV_B] = diff;
        r2.adv[PL_ADV_C] = prod;
        r2.fix[PL_FIX_QM] = one;
        r2.fix[PL_FIX_QO] = one;
        r2.active[PL_ADV_A] = r2.active[PL_ADV_B] = r2.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r2, &i2))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, i2)) || !pl_add_copy(&pb, mk_cell(CIR_COL_ADVICE, PL_ADV_C, i1), mk_cell(CIR_COL_ADVICE, PL_ADV_B, i2)))
          return 0;
        memset(&r3, 0, sizeof r3);
        r3.adv[PL_ADV_A] = g->wires[w->c].val;
        r3.adv[PL_ADV_B] = prod;
        r3.adv[PL_ADV_C] = w->val;
        r3.fix[PL_FIX_QL] = one;
        r3.fix[PL_FIX_QR] = one;
        r3.fix[PL_FIX_QO] = one;
        r3.active[PL_ADV_A] = r3.active[PL_ADV_B] = r3.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r3, &i3))
          return 0;
        if (!pl_add_copy(&pb, cells[w->c], mk_cell(CIR_COL_ADVICE, PL_ADV_A, i3)) || !pl_add_copy(&pb, mk_cell(CIR_COL_ADVICE, PL_ADV_C, i2), mk_cell(CIR_COL_ADVICE, PL_ADV_B, i3)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, i3);
        break;
      }
      case SSA_ISZERO_INV:
        /* Witness cell allocated; constrained by the paired SSA_ISZERO_EQ row. */
        r.adv[PL_ADV_A] = w->val;
        r.active[PL_ADV_A] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx);
        break;
      case SSA_ISZERO_EQ: {
        PlRow r1, r2;
        uint32_t i1 = 0u, i2 = 0u;
        /* Row 1: d * inv - 1 - (-1) * eq = 0 => d * inv + eq - 1 = 0. */
        memset(&r1, 0, sizeof r1);
        r1.adv[PL_ADV_A] = g->wires[w->a].val;
        r1.adv[PL_ADV_B] = g->wires[w->b].val;
        r1.adv[PL_ADV_C] = w->val;
        r1.fix[PL_FIX_QM] = one;
        r1.fix[PL_FIX_QC] = neg1;
        r1.fix[PL_FIX_QO] = neg1;
        r1.active[PL_ADV_A] = r1.active[PL_ADV_B] = r1.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r1, &i1))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, i1)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, i1)))
          return 0;
        /* Row 2: d * eq = 0. */
        memset(&r2, 0, sizeof r2);
        r2.adv[PL_ADV_A] = g->wires[w->a].val;
        r2.adv[PL_ADV_B] = w->val;
        r2.fix[PL_FIX_QM] = one;
        r2.active[PL_ADV_A] = r2.active[PL_ADV_B] = 1u;
        if (!pl_add_row(&pb, &r2, &i2))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, i2)) || !pl_add_copy(&pb, mk_cell(CIR_COL_ADVICE, PL_ADV_C, i1), mk_cell(CIR_COL_ADVICE, PL_ADV_B, i2)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, i1);
        break;
      }
      case SSA_COMBINE_U64:
        r.adv[PL_ADV_A] = g->wires[w->a].val;
        r.adv[PL_ADV_B] = g->wires[w->b].val;
        r.adv[PL_ADV_C] = w->val;
        r.fix[PL_FIX_QL] = one;
        r.fix[PL_FIX_QR] = cir_val_u64(g->field, CIR_SHIFT32);
        r.fix[PL_FIX_QO] = one;
        r.active[PL_ADV_A] = r.active[PL_ADV_B] = r.active[PL_ADV_C] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        if (!pl_add_copy(&pb, cells[w->a], mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx)) || !pl_add_copy(&pb, cells[w->b], mk_cell(CIR_COL_ADVICE, PL_ADV_B, idx)))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_C, idx);
        break;
      case SSA_U64_CARRY:
        r.adv[PL_ADV_A] = w->val;
        r.fix[PL_FIX_QBIT] = one;
        r.active[PL_ADV_A] = 1u;
        if (!pl_add_row(&pb, &r, &idx))
          return 0;
        cells[i] = mk_cell(CIR_COL_ADVICE, PL_ADV_A, idx);
        break;
      case SSA_U64_LO:
      case SSA_U64_HI:
        return diag_fail(pb.diag, "CIRCUIT_LOWER", pb.name, "limb U64 op is Goldilocks-only");
    }
    if (w->range_bits > 0u) {
      if (!pl_emit_range(&pb, cells[i], &w->val, w->range_bits))
        return 0;
    }
  }

  for (i = 0; i < g->eq_count; i++) {
    if (!pl_add_copy(&pb, cells[g->eqs[i].lhs], cells[g->eqs[i].rhs]))
      return 0;
  }

  k = 4u;
  while (k <= CIR_MAX_K && (1u << k) < pb.row_count + CIR_PLONKISH_BLINDING)
    k++;
  if (k > CIR_MAX_K)
    return diag_fail(pb.diag, "CIRCUIT_LOWER", pb.name, "PLONKish circuit exceeds 2^%u rows", CIR_MAX_K);
  nrows = 1u << k;

  memset(out, 0, sizeof *out);
  out->name = g->name;
  out->field = g->field;
  out->mode = CIR_MODE_PLONKISH;
  out->k = k;
  out->rows = nrows;
  out->used_rows = pb.row_count;
  out->advice_count = PL_ADV_COUNT;
  out->fixed_count = PL_FIX_COUNT;
  out->instance_count = 1u;
  out->public_count = g->pub_count;
  out->advice_names = PL_ADV_NAMES;
  out->fixed_names = PL_FIX_NAMES;
  out->advice = arena_alloc(pb.arena, PL_ADV_COUNT * sizeof *out->advice);
  out->fixed = arena_alloc(pb.arena, PL_FIX_COUNT * sizeof *out->fixed);
  out->instance = arena_alloc(pb.arena, sizeof *out->instance);
  if (out->advice == NULL || out->fixed == NULL || out->instance == NULL)
    return diag_fail(pb.diag, "OOM", pb.name, "out of memory");
  for (col = 0; col < PL_ADV_COUNT; col++) {
    out->advice[col] = arena_alloc(pb.arena, (size_t)nrows * sizeof(CirVal));
    if (out->advice[col] == NULL)
      return diag_fail(pb.diag, "OOM", pb.name, "out of memory");
    for (row = 0; row < pb.row_count; row++)
      out->advice[col][row] = pb.rows[row].adv[col];
  }
  for (col = 0; col < PL_FIX_COUNT; col++) {
    out->fixed[col] = arena_alloc(pb.arena, (size_t)nrows * sizeof(CirVal));
    if (out->fixed[col] == NULL)
      return diag_fail(pb.diag, "OOM", pb.name, "out of memory");
    for (row = 0; row < pb.row_count; row++)
      out->fixed[col][row] = pb.rows[row].fix[col];
  }
  out->instance[0] = arena_alloc(pb.arena, (size_t)nrows * sizeof(CirVal));
  if (out->instance[0] == NULL)
    return diag_fail(pb.diag, "OOM", pb.name, "out of memory");
  for (i = 0; i < g->pub_count; i++)
    out->instance[0][i] = g->pubs[i];

  out->copies = pb.copies;
  out->copy_count = pb.copy_count;

  /* 4 PLONKish gates: arith, bit, bit_init, bit_step. */
  gates = arena_alloc(pb.arena, 4u * sizeof *gates);
  p0 = arena_alloc(pb.arena, sizeof *p0);
  p1 = arena_alloc(pb.arena, sizeof *p1);
  p2 = arena_alloc(pb.arena, sizeof *p2);
  p3 = arena_alloc(pb.arena, sizeof *p3);
  if (gates == NULL || p0 == NULL || p1 == NULL || p2 == NULL || p3 == NULL)
    return diag_fail(pb.diag, "OOM", pb.name, "out of memory");

  ea = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_ADVICE, PL_ADV_A, 0);
  eb = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_ADVICE, PL_ADV_B, 0);
  ec = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_ADVICE, PL_ADV_C, 0);
  eql = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QL, 0);
  eqr = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QR, 0);
  eqm = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QM, 0);
  eqc = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QC, 0);
  eqo = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QO, 0);
  eqbit = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QBIT, 0);
  eqinit = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QINIT, 0);
  eqstep = cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_FIXED, PL_FIX_QSTEP, 0);

  /* arith: ql*a + qr*b + qm*a*b + qc - qo*c */
  p0[0] = cir_ex_sub(
      pb.arena, pb.diag, pb.name,
      cir_ex_add(
          pb.arena, pb.diag, pb.name,
          cir_ex_add(
              pb.arena, pb.diag, pb.name,
              cir_ex_mul(pb.arena, pb.diag, pb.name, eql, ea),
              cir_ex_mul(pb.arena, pb.diag, pb.name, eqr, eb)),
          cir_ex_add(
              pb.arena, pb.diag, pb.name,
              cir_ex_mul(pb.arena, pb.diag, pb.name, eqm, cir_ex_mul(pb.arena, pb.diag, pb.name, ea, eb)),
              eqc)),
      cir_ex_mul(pb.arena, pb.diag, pb.name, eqo, ec));
  /* bit: qbit * a * (a - 1) */
  p1[0] = cir_ex_mul(
      pb.arena, pb.diag, pb.name,
      eqbit,
      cir_ex_mul(pb.arena, pb.diag, pb.name, ea, cir_ex_sub(pb.arena, pb.diag, pb.name, ea, cir_ex_const(pb.arena, pb.diag, pb.name, one))));
  /* bit_init: qinit * (c - a) */
  p2[0] = cir_ex_mul(pb.arena, pb.diag, pb.name, eqinit, cir_ex_sub(pb.arena, pb.diag, pb.name, ec, ea));
  /* bit_step: qstep * (c[+1] - 2*c[0] - a[+1]) */
  p3[0] = cir_ex_mul(
      pb.arena, pb.diag, pb.name,
      eqstep,
      cir_ex_sub(
          pb.arena, pb.diag, pb.name,
          cir_ex_sub(
              pb.arena, pb.diag, pb.name,
              cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_ADVICE, PL_ADV_C, 1),
              cir_ex_mul(pb.arena, pb.diag, pb.name, cir_ex_const(pb.arena, pb.diag, pb.name, two), ec)),
          cir_ex_query(pb.arena, pb.diag, pb.name, CIR_COL_ADVICE, PL_ADV_A, 1)));

  if (p0[0] == NULL || p1[0] == NULL || p2[0] == NULL || p3[0] == NULL)
    return 0;

  gates[0].name = "arith";
  gates[0].polys = p0;
  gates[0].poly_count = 1u;
  gates[1].name = "bit";
  gates[1].polys = p1;
  gates[1].poly_count = 1u;
  gates[2].name = "bit_init";
  gates[2].polys = p2;
  gates[2].poly_count = 1u;
  gates[3].name = "bit_step";
  gates[3].polys = p3;
  gates[3].poly_count = 1u;
  out->gates = gates;
  out->gate_count = 4u;

  return pl_check_constrained(&pb, out);
}

/* ---- 6. AIR (Goldilocks) materializer ---- */

enum {
  AIR_FIX_QFIRST = 0,
  AIR_FIX_QSTEP = 1,
  AIR_FIX_QBIT = 2,
  AIR_FIX_QLAST = 3
};

static const char *const AIR_FIX_NAMES[4] = {"q_first", "q_step", "q_bit", "q_last"};

typedef struct {
  const CirExpr **items;
  uint32_t count;
  uint32_t cap;
} ExprBuf;

static int expr_buf_push(Arena *arena, Diag *diag, const char *def, ExprBuf *b, const CirExpr *e) {
  if (e == NULL)
    return 0;
  if (b->count == b->cap) {
    uint32_t ncap = b->cap == 0u ? 32u : b->cap * 2u;
    const CirExpr **ni = arena_alloc(arena, (size_t)ncap * sizeof *ni);
    if (ni == NULL)
      return diag_fail(diag, "OOM", def, "out of memory");
    if (b->count != 0u)
      memcpy(ni, b->items, (size_t)b->count * sizeof *ni);
    b->items = ni;
    b->cap = ncap;
  }
  b->items[b->count++] = e;
  return 1;
}

static const CirExpr *air_wire_expr(Arena *arena, Diag *diag, const char *def, const SsaGraph *g, const uint32_t *col_of, uint32_t wid) {
  if (g->wires[wid].op == SSA_CONST)
    return cir_ex_const(arena, diag, def, g->wires[wid].val);
  return cir_ex_query(arena, diag, def, CIR_COL_ADVICE, col_of[wid], 0);
}

static void air_mark_expr(const CirExpr *e, uint8_t *touched, uint32_t adv_count) {
  if (e == NULL)
    return;
  switch (e->kind) {
    case CIR_EXPR_CONST:
      return;
    case CIR_EXPR_QUERY:
      if (e->col_kind == CIR_COL_ADVICE && e->col < adv_count)
        touched[e->col] = 1u;
      return;
    case CIR_EXPR_NEG:
      air_mark_expr(e->a, touched, adv_count);
      return;
    case CIR_EXPR_ADD:
    case CIR_EXPR_MUL:
      air_mark_expr(e->a, touched, adv_count);
      air_mark_expr(e->b, touched, adv_count);
      return;
  }
}

static int materialize_air(const SsaGraph *g, CirCircuit *out) {
  Arena *arena = g->m->arena;
  Diag *diag = g->m->diag;
  const char *name = g->name;
  uint32_t *col_of;
  uint32_t *bit_col;
  uint32_t *acc_col;
  uint32_t ssa_cols = 0u;
  uint32_t ranged_count = 0u;
  uint32_t adv_count, fix_count, k, nrows, i, row, col;
  CirBoundary *bds;
  uint32_t bd_count = 0u;
  ExprBuf hold_buf, op_buf, path_buf, range_buf;
  const CirExpr *qfirst, *qstep, *qbit, *qlast;
  CirVal one = cir_val_one();
  CirVal two = cir_val_u64(g->field, 2u);
  CirVal shift32 = cir_val_u64(g->field, CIR_SHIFT32);
  CirGate *gates;
  uint32_t gate_count = 0u;
  uint8_t *touched;

  col_of = arena_alloc(arena, ((size_t)g->wire_count + 1u) * sizeof *col_of);
  bit_col = arena_alloc(arena, ((size_t)g->wire_count + 1u) * sizeof *bit_col);
  acc_col = arena_alloc(arena, ((size_t)g->wire_count + 1u) * sizeof *acc_col);
  if (col_of == NULL || bit_col == NULL || acc_col == NULL)
    return diag_fail(diag, "OOM", name, "out of memory");

  for (i = 0; i < g->wire_count; i++) {
    if (g->wires[i].op != SSA_CONST)
      col_of[i] = ssa_cols++;
    if (g->wires[i].range_bits > 0u) {
      if (g->wires[i].range_bits != 32u)
        return diag_fail(diag, "CIRCUIT_LOWER", name, "AIR range check requires 32-bit limbs");
      ranged_count++;
    }
  }
  adv_count = ssa_cols + 2u * ranged_count;
  if (adv_count == 0u)
    return diag_fail(diag, "CIRCUIT_ENTRY", name, "circuit has no advice columns");
  if (adv_count > CIR_MAX_COLS)
    return diag_fail(diag, "CIRCUIT_LOWER", name, "AIR trace width %u exceeds %u columns", adv_count, CIR_MAX_COLS);

  {
    uint32_t next_col = ssa_cols;
    for (i = 0; i < g->wire_count; i++) {
      if (g->wires[i].range_bits == 32u) {
        bit_col[i] = next_col++;
        acc_col[i] = next_col++;
      }
    }
  }

  k = ranged_count > 0u ? 5u : 2u;
  /* instance[0] has one cell for each row, and a public boundary names the INSTANCE row
     pub_idx. The trace grows to the smallest power of two that holds pub_count. */
  while (k < CIR_MAX_K && (1u << k) < g->pub_count)
    k++;
  nrows = 1u << k;
  if (g->pub_count > nrows)
    return diag_fail(diag, "CIRCUIT_LOWER", name, "AIR trace of %u rows cannot hold %u public scalars", nrows, g->pub_count);
  fix_count = ranged_count > 0u ? 4u : 2u;

  memset(out, 0, sizeof *out);
  out->name = name;
  out->field = g->field;
  out->mode = CIR_MODE_AIR;
  out->k = k;
  out->rows = nrows;
  out->used_rows = nrows;
  out->advice_count = adv_count;
  out->fixed_count = fix_count;
  out->instance_count = 1u;
  out->public_count = g->pub_count;
  out->fixed_names = AIR_FIX_NAMES;
  out->advice = arena_alloc(arena, (size_t)adv_count * sizeof *out->advice);
  out->fixed = arena_alloc(arena, (size_t)fix_count * sizeof *out->fixed);
  out->instance = arena_alloc(arena, sizeof *out->instance);
  bds = arena_alloc(arena, ((size_t)g->pub_count + 1u) * sizeof *bds);
  if (out->advice == NULL || out->fixed == NULL || out->instance == NULL || bds == NULL)
    return diag_fail(diag, "OOM", name, "out of memory");

  for (col = 0; col < adv_count; col++) {
    out->advice[col] = arena_alloc(arena, (size_t)nrows * sizeof(CirVal));
    if (out->advice[col] == NULL)
      return diag_fail(diag, "OOM", name, "out of memory");
  }
  for (col = 0; col < fix_count; col++) {
    out->fixed[col] = arena_alloc(arena, (size_t)nrows * sizeof(CirVal));
    if (out->fixed[col] == NULL)
      return diag_fail(diag, "OOM", name, "out of memory");
  }
  out->instance[0] = arena_alloc(arena, (size_t)nrows * sizeof(CirVal));
  if (out->instance[0] == NULL)
    return diag_fail(diag, "OOM", name, "out of memory");
  for (i = 0; i < g->pub_count; i++)
    out->instance[0][i] = g->pubs[i];

  /* Fixed periodic selector columns. */
  out->fixed[AIR_FIX_QFIRST][0] = one;
  for (row = 0; row + 1u < nrows; row++)
    out->fixed[AIR_FIX_QSTEP][row] = one;
  if (ranged_count > 0u) {
    for (row = 0; row < 32u; row++)
      out->fixed[AIR_FIX_QBIT][row] = one;
    out->fixed[AIR_FIX_QLAST][31u] = one;
  }

  /* Trace witness values and public boundaries. */
  for (i = 0; i < g->wire_count; i++) {
    const SsaWire *w = &g->wires[i];
    if (w->op != SSA_CONST) {
      for (row = 0; row < nrows; row++)
        out->advice[col_of[i]][row] = w->val;
    }
    if (w->op == SSA_PUB) {
      bds[bd_count].col = col_of[i];
      bds[bd_count].row = 0u;
      bds[bd_count].is_pub = 1;
      bds[bd_count].pub_idx = w->pub_idx;
      bds[bd_count].val = w->val;
      bd_count++;
    }
    if (w->range_bits == 32u) {
      uint64_t u = w->val.w[0];
      uint64_t acc = 0u;
      if (w->val.w[1] != 0u || w->val.w[2] != 0u || w->val.w[3] != 0u || u > UINT32_MAX)
        return diag_fail(diag, "CIRCUIT_UNSAT", name, "32-bit limb value out of range");
      for (row = 0; row < 32u; row++) {
        uint64_t bit = (u >> (31u - row)) & 1u;
        acc = (row == 0u) ? bit : ((acc << 1) | bit);
        out->advice[bit_col[i]][row] = bit ? one : cir_val_zero();
        out->advice[acc_col[i]][row] = cir_val_u64(g->field, acc);
      }
      if (nrows > 32u) {
        /* Rows after the bit gadget. q_bit is 0 there, so the bit cell is free, but the
           q_step recurrence acc[r+1] = 2*acc[r] + bit[r+1] continues. Row 32 uses
           bit = -2*acc[31] and acc = 0. All later cells stay 0. */
        CirVal last = cir_val_u64(g->field, acc);
        CirVal twice, pad;
        cir_val_add(g->field, &twice, &last, &last);
        cir_val_neg(g->field, &pad, &twice);
        out->advice[bit_col[i]][32u] = pad;
      }
    }
  }
  out->boundaries = bds;
  out->boundary_count = bd_count;

  memset(&hold_buf, 0, sizeof hold_buf);
  memset(&op_buf, 0, sizeof op_buf);
  memset(&path_buf, 0, sizeof path_buf);
  memset(&range_buf, 0, sizeof range_buf);

  qfirst = cir_ex_query(arena, diag, name, CIR_COL_FIXED, AIR_FIX_QFIRST, 0);
  qstep = cir_ex_query(arena, diag, name, CIR_COL_FIXED, AIR_FIX_QSTEP, 0);
  qbit = ranged_count > 0u ? cir_ex_query(arena, diag, name, CIR_COL_FIXED, AIR_FIX_QBIT, 0) : NULL;
  qlast = ranged_count > 0u ? cir_ex_query(arena, diag, name, CIR_COL_FIXED, AIR_FIX_QLAST, 0) : NULL;
  if (qfirst == NULL || qstep == NULL || (ranged_count > 0u && (qbit == NULL || qlast == NULL)))
    return 0;

  /* Hold every SSA wire column constant across transitions rot 0 -> rot 1. */
  for (col = 0; col < ssa_cols; col++) {
    const CirExpr *e = cir_ex_mul(
        arena, diag, name, qstep,
        cir_ex_sub(
            arena, diag, name,
            cir_ex_query(arena, diag, name, CIR_COL_ADVICE, col, 1),
            cir_ex_query(arena, diag, name, CIR_COL_ADVICE, col, 0)));
    if (!expr_buf_push(arena, diag, name, &hold_buf, e))
      return 0;
  }

  /* Row-0 op constraints (gated by q_first). */
  for (i = 0; i < g->wire_count; i++) {
    const SsaWire *w = &g->wires[i];
    const CirExpr *ez = w->op == SSA_CONST ? NULL : cir_ex_query(arena, diag, name, CIR_COL_ADVICE, col_of[i], 0);
    const CirExpr *ea, *eb, *ec, *body = NULL;
    int need_body = 0;
    if (w->op != SSA_CONST && ez == NULL)
      return 0;
    if (w->is_bool && ez != NULL) {
      const CirExpr *bpoly = cir_ex_mul(
          arena, diag, name, qfirst,
          cir_ex_mul(arena, diag, name, ez, cir_ex_sub(arena, diag, name, ez, cir_ex_const(arena, diag, name, one))));
      if (!expr_buf_push(arena, diag, name, &op_buf, bpoly))
        return 0;
    }
    switch (w->op) {
      case SSA_PUB:
      case SSA_WIT:
      case SSA_CONST:
      case SSA_ISZERO_INV:
      case SSA_U64_CARRY:
        break;
      case SSA_ADD:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(arena, diag, name, cir_ex_add(arena, diag, name, ea, eb), ez);
        need_body = 1;
        break;
      case SSA_SUB:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(arena, diag, name, cir_ex_sub(arena, diag, name, ea, eb), ez);
        need_body = 1;
        break;
      case SSA_MUL:
      case SSA_BOOL_AND:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(arena, diag, name, cir_ex_mul(arena, diag, name, ea, eb), ez);
        need_body = 1;
        break;
      case SSA_NEG:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        body = cir_ex_add(arena, diag, name, ea, ez);
        need_body = 1;
        break;
      case SSA_INV:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        body = cir_ex_sub(arena, diag, name, cir_ex_mul(arena, diag, name, ea, ez), cir_ex_const(arena, diag, name, one));
        need_body = 1;
        break;
      case SSA_BOOL_NOT:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        body = cir_ex_sub(arena, diag, name, cir_ex_sub(arena, diag, name, cir_ex_const(arena, diag, name, one), ea), ez);
        need_body = 1;
        break;
      case SSA_BOOL_OR:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(
            arena, diag, name,
            cir_ex_sub(arena, diag, name, cir_ex_add(arena, diag, name, ea, eb), cir_ex_mul(arena, diag, name, ea, eb)),
            ez);
        need_body = 1;
        break;
      case SSA_BOOL_XOR:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(
            arena, diag, name,
            cir_ex_sub(
                arena, diag, name,
                cir_ex_add(arena, diag, name, ea, eb),
                cir_ex_mul(arena, diag, name, cir_ex_const(arena, diag, name, two), cir_ex_mul(arena, diag, name, ea, eb))),
            ez);
        need_body = 1;
        break;
      case SSA_BOOL_EQ:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(
            arena, diag, name,
            cir_ex_add(
                arena, diag, name,
                cir_ex_sub(arena, diag, name, cir_ex_const(arena, diag, name, one), cir_ex_add(arena, diag, name, ea, eb)),
                cir_ex_mul(arena, diag, name, cir_ex_const(arena, diag, name, two), cir_ex_mul(arena, diag, name, ea, eb))),
            ez);
        need_body = 1;
        break;
      case SSA_BOOL_IF:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        ec = air_wire_expr(arena, diag, name, g, col_of, w->c);
        body = cir_ex_sub(
            arena, diag, name,
            cir_ex_add(arena, diag, name, ec, cir_ex_mul(arena, diag, name, ea, cir_ex_sub(arena, diag, name, eb, ec))),
            ez);
        need_body = 1;
        break;
      case SSA_COMBINE_U64:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        body = cir_ex_sub(
            arena, diag, name,
            cir_ex_add(arena, diag, name, ea, cir_ex_mul(arena, diag, name, cir_ex_const(arena, diag, name, shift32), eb)),
            ez);
        need_body = 1;
        break;
      case SSA_ISZERO_EQ: {
        const CirExpr *p_one, *p_two;
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        /* d * inv + eq - 1 = 0 */
        p_one = cir_ex_mul(
            arena, diag, name, qfirst,
            cir_ex_sub(
                arena, diag, name,
                cir_ex_add(arena, diag, name, cir_ex_mul(arena, diag, name, ea, eb), ez),
                cir_ex_const(arena, diag, name, one)));
        /* d * eq = 0 */
        p_two = cir_ex_mul(arena, diag, name, qfirst, cir_ex_mul(arena, diag, name, ea, ez));
        if (!expr_buf_push(arena, diag, name, &op_buf, p_one) || !expr_buf_push(arena, diag, name, &op_buf, p_two))
          return 0;
        break;
      }
      case SSA_U64_LO:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        ec = air_wire_expr(arena, diag, name, g, col_of, w->c);
        /* al + bl - zl - 2^32 * carry = 0 */
        body = cir_ex_sub(
            arena, diag, name,
            cir_ex_sub(arena, diag, name, cir_ex_add(arena, diag, name, ea, eb), ez),
            cir_ex_mul(arena, diag, name, cir_ex_const(arena, diag, name, shift32), ec));
        need_body = 1;
        break;
      case SSA_U64_HI:
        ea = air_wire_expr(arena, diag, name, g, col_of, w->a);
        eb = air_wire_expr(arena, diag, name, g, col_of, w->b);
        ec = air_wire_expr(arena, diag, name, g, col_of, w->c);
        body = cir_ex_sub(arena, diag, name, cir_ex_add(arena, diag, name, cir_ex_add(arena, diag, name, ea, eb), ec), ez);
        need_body = 1;
        break;
    }
    if (need_body) {
      if (body == NULL || !expr_buf_push(arena, diag, name, &op_buf, cir_ex_mul(arena, diag, name, qfirst, body)))
        return 0;
    }
    if (w->range_bits == 32u) {
      const CirExpr *eb0 = cir_ex_query(arena, diag, name, CIR_COL_ADVICE, bit_col[i], 0);
      const CirExpr *eb1 = cir_ex_query(arena, diag, name, CIR_COL_ADVICE, bit_col[i], 1);
      const CirExpr *ea0 = cir_ex_query(arena, diag, name, CIR_COL_ADVICE, acc_col[i], 0);
      const CirExpr *ea1 = cir_ex_query(arena, diag, name, CIR_COL_ADVICE, acc_col[i], 1);
      const CirExpr *ew0 = cir_ex_query(arena, diag, name, CIR_COL_ADVICE, col_of[i], 0);
      if (!expr_buf_push(
              arena, diag, name, &range_buf,
              cir_ex_mul(arena, diag, name, qbit, cir_ex_mul(arena, diag, name, eb0, cir_ex_sub(arena, diag, name, eb0, cir_ex_const(arena, diag, name, one))))))
        return 0;
      if (!expr_buf_push(arena, diag, name, &range_buf, cir_ex_mul(arena, diag, name, qfirst, cir_ex_sub(arena, diag, name, ea0, eb0))))
        return 0;
      if (!expr_buf_push(
              arena, diag, name, &range_buf,
              cir_ex_mul(
                  arena, diag, name, qstep,
                  cir_ex_sub(
                      arena, diag, name,
                      cir_ex_sub(arena, diag, name, ea1, cir_ex_mul(arena, diag, name, cir_ex_const(arena, diag, name, two), ea0)),
                      eb1))))
        return 0;
      if (!expr_buf_push(arena, diag, name, &range_buf, cir_ex_mul(arena, diag, name, qlast, cir_ex_sub(arena, diag, name, ea0, ew0))))
        return 0;
    }
  }

  /* Path end equalities at row 0. */
  for (i = 0; i < g->eq_count; i++) {
    const CirExpr *el, *er;
    if (g->eqs[i].lhs == g->eqs[i].rhs)
      continue;
    el = air_wire_expr(arena, diag, name, g, col_of, g->eqs[i].lhs);
    er = air_wire_expr(arena, diag, name, g, col_of, g->eqs[i].rhs);
    if (!expr_buf_push(arena, diag, name, &path_buf, cir_ex_mul(arena, diag, name, qfirst, cir_ex_sub(arena, diag, name, el, er))))
      return 0;
  }

  gates = arena_alloc(arena, 4u * sizeof *gates);
  if (gates == NULL)
    return diag_fail(diag, "OOM", name, "out of memory");
  if (hold_buf.count > 0u) {
    gates[gate_count].name = "hold";
    gates[gate_count].polys = hold_buf.items;
    gates[gate_count].poly_count = hold_buf.count;
    gate_count++;
  }
  if (op_buf.count > 0u) {
    gates[gate_count].name = "ops";
    gates[gate_count].polys = op_buf.items;
    gates[gate_count].poly_count = op_buf.count;
    gate_count++;
  }
  if (path_buf.count > 0u) {
    gates[gate_count].name = "path";
    gates[gate_count].polys = path_buf.items;
    gates[gate_count].poly_count = path_buf.count;
    gate_count++;
  }
  if (range_buf.count > 0u) {
    gates[gate_count].name = "range";
    gates[gate_count].polys = range_buf.items;
    gates[gate_count].poly_count = range_buf.count;
    gate_count++;
  }
  out->gates = gates;
  out->gate_count = gate_count;

  /* Every trace column must appear in at least one non-hold constraint or boundary. */
  touched = arena_alloc(arena, (size_t)adv_count + 1u);
  if (touched == NULL)
    return diag_fail(diag, "OOM", name, "out of memory");
  for (i = 0; i < bd_count; i++)
    touched[bds[i].col] = 1u;
  for (i = 0; i < op_buf.count; i++)
    air_mark_expr(op_buf.items[i], touched, adv_count);
  for (i = 0; i < path_buf.count; i++)
    air_mark_expr(path_buf.items[i], touched, adv_count);
  for (i = 0; i < range_buf.count; i++)
    air_mark_expr(range_buf.items[i], touched, adv_count);
  for (col = 0; col < adv_count; col++) {
    if (!touched[col])
      return diag_fail(diag, "CIRCUIT_UNCONSTRAINED", name, "AIR trace column %u is in no constraint", col);
  }
  return 1;
}

/* ---- 7. Top-level entry filter and program lowering ---- */

static int type_ends_in_proof(Machine *m, const Value *ty) {
  uint32_t level = 1000000u;
  uint32_t steps = 0u;
  while (ty != NULL && ty->kind == VAL_PI && steps < 64u) {
    const Value *var = val_var(m, level++);
    ty = var == NULL ? NULL : closure_apply(m, ty, var);
    steps++;
  }
  return val_is(ty, OP_PROOF);
}

static int lower_zk_entry(Machine *m, uint32_t def_idx, CirMode mode, CirField field, CirCircuit *out) {
  const DefInfo *def = &m->defs[def_idx];
  const Core *body = def->body;
  const Value *p_ty, *w_ty, *rel_val, *stmt_val, *wit_val, *r_val;
  const Value *sym_pub, *sym_wit, *rel1, *rel_body, *path_ty;
  SsaGraph g;
  uint32_t i;

  m->def = def->name;
  m->fuel = EVAL_FUEL_STEPS;
  if (def->law_only)
    return diag_fail(m->diag, "CIRCUIT_ENTRY", def->name, "law-only definition cannot be lowered to a circuit");
  if (body == NULL || body->kind != CORE_OP || body->op != OP_ZK_PROVE || body->argc != 6u)
    return diag_fail(m->diag, "CIRCUIT_ENTRY", def->name, "Proof definition is not a top-level zkProve call");

  p_ty = eval_core(m, NULL, body->args[0]);
  w_ty = p_ty == NULL ? NULL : eval_core(m, NULL, body->args[1]);
  rel_val = w_ty == NULL ? NULL : eval_core(m, NULL, body->args[2]);
  stmt_val = rel_val == NULL ? NULL : eval_core(m, NULL, body->args[3]);
  wit_val = stmt_val == NULL ? NULL : eval_core(m, NULL, body->args[4]);
  r_val = wit_val == NULL ? NULL : eval_core(m, NULL, body->args[5]);
  if (r_val == NULL)
    return 0;

  if (!val_is(stmt_val, OP_STMT_VAL) || stmt_val->argc != 2u)
    return diag_fail(m->diag, "CIRCUIT_ENTRY", def->name, "zkProve statement is not a closed mkStmt");
  if (!val_is(wit_val, OP_WITNESS_VAL) || wit_val->argc != 2u)
    return diag_fail(m->diag, "CIRCUIT_ENTRY", def->name, "zkProve witness is not a closed mkWitness");

  memset(&g, 0, sizeof g);
  g.m = m;
  g.name = def->name;
  g.field = field;
  g.mode = mode;

  sym_pub = bind_input(&g, p_ty, stmt_val->args[1], 1);
  if (sym_pub == NULL)
    return 0;
  sym_wit = bind_input(&g, w_ty, wit_val->args[1], 0);
  if (sym_wit == NULL)
    return 0;

  rel1 = apply_value(m, rel_val, sym_pub);
  rel_body = rel1 == NULL ? NULL : apply_value(m, rel1, sym_wit);
  if (rel_body == NULL)
    return 0;
  if (rel_body->kind != VAL_PATHP || rel_body->argc != 2u)
    return diag_fail(m->diag, "CIRCUIT_ENTRY", def->name, "relation body does not reduce to a Path");

  path_ty = closure_apply(m, rel_body, val_ivar(m, 900000u));
  if (path_ty == NULL)
    return 0;
  if (!lower_path_eq(&g, path_ty, rel_body->args[0], rel_body->args[1]))
    return 0;

  for (i = 0; i < g.binder_count; i++) {
    if (!g.binders[i].is_public && !g.binders[i].used)
      return diag_fail(m->diag, "CIRCUIT_UNCONSTRAINED", def->name, "witness binder %u is not constrained by the relation", i);
  }

  switch (mode) {
    case CIR_MODE_PLONKISH:
      if (!materialize_plonkish(&g, out))
        return 0;
      break;
    case CIR_MODE_AIR:
      if (!materialize_air(&g, out))
        return 0;
      break;
  }

  return cir_check(out, m->diag);
}

int circuit_lower_program(Machine *m, CirMode mode, CirProgram *prog) {
  CirField field = mode == CIR_MODE_PLONKISH ? CIR_FIELD_BN254 : CIR_FIELD_GOLDILOCKS;
  CirCircuit *circuits = arena_alloc(m->arena, ((size_t)m->def_count + 1u) * sizeof *circuits);
  size_t count = 0u;
  uint32_t i;

  prog->field = field;
  prog->mode = mode;
  prog->circuits = circuits;
  prog->circuit_count = 0u;
  if (circuits == NULL)
    return diag_fail(m->diag, "OOM", NULL, "out of memory");

  for (i = 0; i < m->def_count; i++) {
    const DefInfo *def = &m->defs[i];
    if (def->origin != ORIGIN_PROGRAM)
      continue;
    if (val_is(def->type, OP_PROOF)) {
      if (!lower_zk_entry(m, i, mode, field, &circuits[count]))
        return 0;
      count++;
    } else if (def->type != NULL && def->type->kind == VAL_PI && type_ends_in_proof(m, def->type)) {
      return diag_fail(m->diag, "CIRCUIT_ENTRY", def->name, "open entry: circuit entry must be a closed Proof, not a function");
    }
  }
  if (count == 0u)
    return diag_fail(m->diag, "CIRCUIT_ENTRY", NULL, "program has no top-level zkProve entry");
  prog->circuit_count = count;
  return 1;
}

int circuit_write_summary(const CirProgram *prog, FILE *out) {
  const char *fname = prog->field == CIR_FIELD_BN254 ? "bn254" : "goldilocks";
  const char *mname = prog->mode == CIR_MODE_PLONKISH ? "plonkish" : "air";
  size_t i;
  for (i = 0; i < prog->circuit_count; i++) {
    const CirCircuit *c = &prog->circuits[i];
    if (fprintf(
            out,
            "circuit %s field=%s mode=%s rows=%u k=%u advice=%u fixed=%u instance=%u gates=%u copies=%u lookups=%u boundaries=%u sat=ok\n",
            c->name, fname, mname, c->rows, c->k, c->advice_count, c->fixed_count, c->instance_count, c->gate_count, c->copy_count, c->lookup_count, c->boundary_count) < 0)
      return 0;
  }
  return 1;
}
