/* The lowering of a checked program to EVM code (slice K4a). `langc build`
   writes the creation code: it stores each nonzero word of the `init` state
   in the storage layout below, then returns the runtime code. In K4a the
   runtime code reverts each call; slice K4b adds the dispatch. The evaluator
   is the reference: `init` is a closed term, so the build stores its normal
   form.

   The storage layout: field i of the state is at slot i. A word field (Nat,
   Flag, U256, Addr) is one word in its slot. A List of words has its length
   n at slot s and element j at keccak256(s) + (n-1-j), thus the head is the
   last word and a cons writes one new word (C-c9-1). A Map of words has the
   value at key k at keccak256(k . s), with k and s each as a 32-byte word.
   Other fields give REFUSE_LOWER. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esm.h"
#include "evm.h"
#include "front/check.h"
#include "ir.h"
#include "keccak.h"
#include "lower.h"
#include "wasm.h"

typedef unsigned char Word[32];

/* The storage form of a state field. */
typedef enum { FORM_WORD, FORM_LIST, FORM_MAP, FORM_NONE } Form;

static int is_word_type(const Machine *m, const Value *t) {
  return val_is(t, OP_NAT) || val_is(t, OP_FLAG) || val_is(t, OP_U256) || val_is(t, OP_ADDR) || val_is(t, OP_BYTES32)
         || (m != NULL && m->has_time && val_is(t, OP_FAMILY) && t->inst == m->time_family);
}

static Form form_of(const Machine *m, const Value *t) {
  if (is_word_type(m, t)) return FORM_WORD;
  if (val_is(t, OP_LIST) && t->argc == 1 && is_word_type(m, t->args[0])) return FORM_LIST;
  if (val_is(t, OP_KMAP) && t->argc == 2 && is_word_type(m, t->args[0]) && is_word_type(m, t->args[1])) return FORM_MAP;
  return FORM_NONE;
}

/* The name of a field type that K4a does not lower, for REFUSE_LOWER. */
static const char *form_name(const Value *t) {
  return val_is(t, OP_OPTION) ? "an Option"
         : val_is(t, OP_PROD) ? "a Prod"
         : val_is(t, OP_LIST) ? "a List of a type that is not a word"
         : val_is(t, OP_KMAP) ? "a Map with a key or a value that is not a word"
         : "not a word, a List of words or a Map of words";
}

/* Big-endian words: Nat as an unsigned 64-bit value, U256 and Addr from the
   limbs (limb 0 is the low limb), Flag as 0 or 1. */
static void word_u64(Word w, uint64_t n) {
  memset(w, 0, sizeof(Word));
  for (int i = 0; i < 8; i++) w[31 - i] = (unsigned char)(n >> (8 * i));
}

static void word_u256(Word w, const U256 *x) {
  for (int i = 0; i < 32; i++) w[31 - i] = (unsigned char)(x->limb[i / 8] >> (8 * (i % 8)));
}

/* Returns 1 and the word of V, or 0 when V is not a closed word value. */
static int word_of(const Value *v, Word w) {
  if (v != NULL && (v->kind == VAL_NAT || v->kind == VAL_TIME)) {
    word_u64(w, v->nat);
    return 1;
  }
  if (v != NULL && v->kind == VAL_WORD && v->word != NULL) {
    word_u256(w, v->word);
    return 1;
  }
  if (v != NULL && (val_is(v, OP_FLAG_YES) || val_is(v, OP_FLAG_NO))) {
    word_u64(w, (uint64_t)val_is(v, OP_FLAG_YES));
    return 1;
  }
  return 0;
}

/* OUT = keccak256(A . B), or keccak256(A) when B is NULL. */
static void word_hash(Word out, const Word a, const Word b) {
  unsigned char data[64];
  memcpy(data, a, 32);
  if (b != NULL) memcpy(data + 32, b, 32);
  keccak256(data, b != NULL ? 64u : 32u, out);
}

/* OUT = BASE + N modulo 2^256. */
static void word_add(Word out, const Word base, uint64_t n) {
  unsigned carry = 0;
  for (int i = 31; i >= 0; i--) {
    unsigned sum = base[i] + (unsigned)(n & 0xffu) + carry;
    out[i] = (unsigned char)sum;
    carry = sum >> 8;
    n >>= 8;
  }
}

/* The (slot, value) word pairs of the start state. AT is NULL in the first
   walk, which only counts the pairs. */
typedef struct {
  unsigned char (*at)[64];
  size_t count;
} Pairs;

static void pair_add(Pairs *p, const Word slot, const Word value) {
  if (p->at != NULL) {
    memcpy(p->at[p->count], slot, 32);
    memcpy(p->at[p->count] + 32, value, 32);
  }
  p->count++;
}

/* Adds the pairs of field I of FORM with the value V. Returns 1, or 0 when V
   is not a closed value of FORM. */
static int lower_field(Pairs *p, uint64_t i, Form form, const Value *v) {
  Word slot, value, at, key;
  word_u64(slot, i);
  if (form == FORM_WORD) {
    if (!word_of(v, value)) return 0;
    pair_add(p, slot, value);
    return 1;
  }
  if (form == FORM_LIST) {
    Word base;
    uint64_t n = 0;
    const Value *u = v;
    word_hash(base, slot, NULL);
    for (; val_is(u, OP_CONS) && u->argc == 2; u = u->args[1]) n++;
    if (!val_is(u, OP_NIL) || n > (uint64_t)LIST_MAX) return 0;
    for (uint64_t j = 0; j < n; j++, v = v->args[1]) {
      if (!word_of(v->args[0], value)) return 0;
      word_add(at, base, n - 1u - j);
      pair_add(p, at, value);
    }
    word_u64(value, n);
    pair_add(p, slot, value);
    return 1;
  }
  if (form != FORM_MAP) return 0;
  if (!val_is(v, OP_KMAP_OF) || v->argc % 2u != 0) return 0;
  for (uint32_t j = 0; j < v->argc; j += 2u) {
    if (!word_of(v->args[j], key) || !word_of(v->args[j + 1u], value)) return 0;
    word_hash(at, key, slot);
    pair_add(p, at, value);
  }
  return 1;
}

static const Value *field_type(Machine *m, const CtorInfo *ci, uint32_t i) {
  m->fuel = EVAL_FUEL_STEPS;
  return eval_core(m, NULL, ci->fields[i].type);
}

/* Walks the fields of STATE into P. Returns 1, or 0 after a diagnostic. */
static int lower_state(Machine *m, const CtorInfo *ci, const Value *state, Pairs *p) {
  for (uint32_t i = 0; i < ci->field_count; i++) {
    const Value *ft = field_type(m, ci, i);
    if (ft == NULL) return 0;
    if (!lower_field(p, i, form_of(m, ft), state->args[i]))
      return diag_fail(m->diag, "REFUSE_LOWER", ci->fields[i].name,
                       "the init value of the field is not a closed value");
  }
  return 1;
}

static int build_status(Machine *m, EvmBuild result) {
  switch (result) {
    case EVM_BUILD_OK: return 0;
    case EVM_BUILD_SIZE:
      return diag_fail(m->diag, "EVM_SIZE", NULL, "the contract code is longer than the EIP-3860 or EIP-170 limit") + 1;
    case EVM_BUILD_OOM: return diag_fail(m->diag, "OOM", NULL, "out of memory") + 1;
    case EVM_BUILD_WRITE: return diag_fail(m->diag, "IO_WRITE", NULL, "the code buffer write failed") + 2;
    case EVM_BUILD_IR:
      return diag_fail(m->diag, "REFUSE_LOWER", NULL, "an entry has an IR form that the EVM back end does not lower") + 1;
    case EVM_BUILD_SIGNATURE:
      return diag_fail(m->diag, "EVM_SIGNATURE", NULL, "the signature of an entry is longer than 255 bytes") + 1;
    case EVM_BUILD_SELECTOR:
      return diag_fail(m->diag, "EVM_SELECTOR", NULL, "two entries have the same four-byte ABI selector") + 1;
  }
  return 1;
}

/* The residual of an entry (slice K4b, C-K4-2): the normal form of the
   entry body with the Env at level 0, the state at level 1 and the arguments
   at levels 2, 3, ... The walk is the walk of role_of in check.c, with the
   Env family found by name. */
typedef struct {
  uint32_t def;
  uint32_t arg_count;
  const Value *arg_types[ENTRY_PARAMS_MAX];
  const Value *result; /* a view: the type of its word */
  const Value *body;   /* an entry: Option (Prod State (List Out)); a view: one word; open in the levels */
} Residual;

static uint32_t family_named(const Machine *m, const char *name) {
  uint32_t found = m->family_count;
  for (uint32_t i = 0; i < m->family_count; i++)
    if (strcmp(m->families[i].name, name) == 0) found = i;
  return found;
}

static int is_family_value(const Value *t, uint32_t family) {
  return t != NULL && val_is(t, OP_FAMILY) && t->inst == family;
}

/* 1 when def I is an entry and 2 when it is a view (C-K4-10: the result is
   one word); then R holds its residual. 0 for a helper. -1 after a
   diagnostic. */
static int residualize(Machine *m, uint32_t env, uint32_t out, uint32_t i, Residual *r) {
  const Value *t = m->defs[i].type;
  memset(r, 0, sizeof *r);
  r->def = i;
  m->def = m->defs[i].name;
  m->fuel = EVAL_FUEL_STEPS;
  if (t == NULL || t->kind != VAL_PI || !is_family_value(t->dom, env)) return 0;
  t = closure_apply(m, t, val_var(m, 0));
  if (t == NULL) return -1;
  if (t->kind != VAL_PI || !is_family_value(t->dom, m->state_family)) return 0;
  t = closure_apply(m, t, val_var(m, 1));
  if (t == NULL) return -1;
  while (t->kind == VAL_PI && r->arg_count < ENTRY_PARAMS_MAX && is_word_type(m, t->dom)) {
    r->arg_types[r->arg_count] = t->dom;
    t = closure_apply(m, t, val_var(m, r->arg_count + 2u));
    if (t == NULL) return -1;
    r->arg_count++;
  }
  uint32_t refusal = family_named(m, "Refusal");
  const Value *p = val_is(t, OP_OPTION) && val_is(t->args[0], OP_PROD) ? t->args[0]
                 : val_is(t, OP_SUM) && refusal < m->family_count && is_family_value(t->args[0], refusal) && val_is(t->args[1], OP_PROD) ? t->args[1]
                 : NULL;
  int entry = p != NULL && is_family_value(p->args[0], m->state_family) && val_is(p->args[1], OP_LIST)
              && is_family_value(p->args[1]->args[0], out);
  int role = is_word_type(m, t) ? 2 : entry;
  if (role == 0) return 0;
  r->result = t;
  m->fuel = EVAL_FUEL_STEPS;
  m->lower_time = 1;
  const Value *v = def_value(m, i);
  for (uint32_t k = 0; v != NULL && k < r->arg_count + 2u; k++) v = apply_value(m, v, val_var(m, k));
  m->lower_time = 0;
  r->body = v;
  return v == NULL ? -1 : role;
}

/* The lowering of the residuals to IR (slice K4b1, C-K4-2, S1-9). An
   entry body is a tree of flagIf and Option combinators (bind, map, option,
   addFits, mulFits, u256AddFits, u256MulFits, nonZero) over none or
   some (pair STATE OUT). STATE gives one SSTORE for each field that is not
   its own old value, after the values are in locals (thus a store does not
   change a later load). OUT forces its field words before any store, then
   emits LOG and CALL after the stores. Other residuals give REFUSE_LOWER. */
typedef struct {
  const IrStmt **items;
  size_t count;
  size_t cap;
} Stmts;

typedef struct {
  Machine *m;
  const CtorInfo *state;
  const CtorInfo *env;
  uint32_t locals;
  const char *entry;
} Low;

static void *low_alloc(Low *l, size_t size) {
  void *p = arena_alloc(l->m->arena, size);
  if (p == NULL) diag_fail(l->m->diag, "OOM", NULL, "out of memory");
  else memset(p, 0, size);
  return p;
}

static int push(Low *l, Stmts *b, const IrStmt *s) {
  if (s == NULL) return 0;
  if (b->count == b->cap) {
    size_t cap = b->cap == 0 ? 8u : b->cap * 2u;
    const IrStmt **items = low_alloc(l, cap * sizeof *items);
    if (items == NULL) return 0;
    if (b->count > 0) memcpy(items, b->items, b->count * sizeof *items);
    b->items = items;
    b->cap = cap;
  }
  b->items[b->count++] = s;
  return 1;
}

static IrBlock block_of(const Stmts *b) {
  IrBlock out = {(const IrStmt *const *)b->items, b->count};
  return out;
}

static IrStmt *new_stmt(Low *l, IrStmtKind kind) {
  IrStmt *s = low_alloc(l, sizeof *s);
  if (s != NULL) s->kind = kind;
  return s;
}

static IrExpr *new_expr(Low *l, IrExprKind kind) {
  IrExpr *e = low_alloc(l, sizeof *e);
  if (e != NULL) e->kind = kind;
  return e;
}

static const IrExpr *ir_const(Low *l, uint64_t n) {
  IrExpr *e = new_expr(l, IR_EXPR_CONST);
  if (e != NULL) e->value = n;
  return e;
}

static const IrExpr *ir_local(Low *l, uint32_t local) {
  IrExpr *e = new_expr(l, IR_EXPR_LOCAL);
  if (e != NULL) e->local = local;
  return e;
}

static const IrExpr *ir_binary(Low *l, IrOp op, const IrExpr *a, const IrExpr *b) {
  IrExpr *e = a != NULL && b != NULL ? new_expr(l, IR_EXPR_BINARY) : NULL;
  if (e != NULL) {
    e->op = op;
    e->left = a;
    e->right = b;
  }
  return e;
}

static const IrExpr *ir_sload(Low *l, const IrExpr *slot) {
  IrExpr *e = slot != NULL ? new_expr(l, IR_EXPR_SLOAD) : NULL;
  if (e != NULL) e->left = slot;
  return e;
}

/* B gets local := E; the result is the local, or NULL after a diagnostic. */
static const IrExpr *ir_set(Low *l, Stmts *b, const IrExpr *e) {
  IrStmt *s = e != NULL ? new_stmt(l, IR_STMT_SET) : NULL;
  if (s == NULL) return NULL;
  s->local = l->locals++;
  s->expr = e;
  return push(l, b, s) ? ir_local(l, s->local) : NULL;
}

static int is_op(const Value *v, Op op) {
  return v != NULL && (v->kind == VAL_OP || v->kind == VAL_STUCK) && v->op == op;
}

/* 1 when V is the projection of field FIELD of the variable at LEVEL. */
static int field_of(const Value *v, uint32_t level, uint32_t *field) {
  if (!is_op(v, OP_PROJ) || v->argc < 1 || v->args[0]->kind != VAL_VAR || v->args[0]->nat != level) return 0;
  *field = v->field;
  return 1;
}

/* S4 R31: a point constructor is a family value as before. A path
   constructor residual (an interval argument that is not an end) and a
   formal hcomp at a HIT (VAL_OP, not VAL_STUCK) are not words. */
static const char *value_name(const Low *l, const Value *v) {
  if (v == NULL) return "no value";
  switch (v->kind) {
    case VAL_OP:
    case VAL_STUCK:
      if (v->op == OP_CTOR && v->inst < l->m->ctor_count && l->m->ctors[v->inst].interval_count > 0u)
        return "a path constructor";
      if (v->kind == VAL_OP && v->op == OP_HCOMP) return "a formal hcomp";
      return op_name(l->m, v->op, v->inst, v->field);
    case VAL_LAM: return "a closure";
    case VAL_UNIV: return "a universe";
    case VAL_PI: return "a Pi type";
    case VAL_SIGMA: return "a Sigma type";
    case VAL_APP: return "an application of a variable (recursion that is not a List fold)";
    case VAL_VAR: return "the Env or the state as one value";
    case VAL_PLAM:
    case VAL_PAPP: return "a path";
    case VAL_IVAL: return "an interval";
    case VAL_PATHP: return "a path type";
    case VAL_NAT:
    case VAL_TIME:
    case VAL_WORD: return "a word";
  }
  return "an unknown value";
}

static int refuse(Low *l, const Value *v, const char *where) {
  return diag_fail(l->m->diag, "REFUSE_LOWER", l->entry, "K4c does not lower %s %s", value_name(l, v), where);
}

/* S1-9 / Q-S2-3: 3-argument arithmetic ops erase their Fits proof argument
   (args[2]). S4 U3: the ops are the exact EVM ADD and MUL (S1-1). */
static const struct {
  Op op;
  IrOp ir;
  uint32_t argc;
} BINARY_OPS[] = {
    {OP_NAT_ADD, IR_OP_WORD_ADD, 3},   {OP_NAT_SUB, IR_OP_SUB, 2},        {OP_NAT_MUL, IR_OP_WORD_MUL, 3},
    {OP_NAT_DIV, IR_OP_DIV, 2},        {OP_NAT_MOD, IR_OP_MOD, 2},        {OP_NAT_EQ, IR_OP_EQ, 2},
    {OP_NAT_LE, IR_OP_LE, 2},          {OP_U256_ADD, IR_OP_WORD_ADD, 3},  {OP_U256_SUB, IR_OP_SUB, 2},
    {OP_U256_MUL, IR_OP_WORD_MUL, 3},  {OP_U256_DIV, IR_OP_DIV, 2},       {OP_U256_LE, IR_OP_LE, 2},
    {OP_U256_EQ, IR_OP_EQ, 2},         {OP_U256_MIN, IR_OP_MIN, 2},       {OP_ADDR_EQ, IR_OP_EQ, 2},
    {OP_BYTES32_EQ, IR_OP_EQ, 2},
};

static int form_at(Low *l, uint32_t field) {
  return field < l->state->field_count ? (int)form_of(l->m, field_type(l->m, l->state, field)) : (int)FORM_NONE;
}

static const IrExpr *lower_expr(Low *l, Stmts *b, const Value *v);

/* B gets LOCAL := E. */
static int push_set(Low *l, Stmts *b, uint32_t local, const IrExpr *e) {
  IrStmt *s = e != NULL ? new_stmt(l, IR_STMT_SET) : NULL;
  if (s == NULL) return 0;
  s->local = local;
  s->expr = e;
  return push(l, b, s);
}

/* BASE = keccak256(slot) of the List FIELD: the word of element n-1 (C-c9-1). */
static const IrExpr *list_base(Low *l, uint32_t field) {
  Word slot;
  IrExpr *base = new_expr(l, IR_EXPR_WORD);
  unsigned char *w = base != NULL ? low_alloc(l, sizeof(Word)) : NULL;
  if (w == NULL) return NULL;
  word_u64(slot, field);
  word_hash(w, slot, NULL);
  base->word = w;
  return base;
}

/* flagIf at a word position: an IF that sets one local in each branch. */
static const IrExpr *lower_if_value(Low *l, Stmts *b, const Value *v) {
  const IrExpr *cond = lower_expr(l, b, v->args[0]);
  uint32_t local = l->locals++;
  Stmts arms[2] = {{NULL, 0, 0}, {NULL, 0, 0}};
  IrStmt *s = cond != NULL ? new_stmt(l, IR_STMT_IF) : NULL;
  for (int k = 0; s != NULL && k < 2; k++) {
    if (!push_set(l, &arms[k], local, lower_expr(l, &arms[k], v->args[1 + k]))) s = NULL;
  }
  if (s == NULL) return NULL;
  s->expr = cond;
  s->body = block_of(&arms[0]);
  s->otherwise = block_of(&arms[1]);
  return push(l, b, s) ? ir_local(l, local) : NULL;
}

/* Emit an IF on COND into B, and a matching IF into FX when FX is non-NULL
   and either branch has effects (saving a non-local COND into a local before
   state stores, C-K4d-2). */
static int emit_if(Low *l, Stmts *b, Stmts *fx, const IrExpr *cond,
                   const Stmts *yes, const Stmts *no,
                   const Stmts *fx_yes, const Stmts *fx_no) {
  int effects = fx != NULL && (fx_yes->count + fx_no->count > 0);
  if (cond == NULL) return 0;
  if (effects && cond->kind != IR_EXPR_LOCAL) cond = ir_set(l, b, cond);
  IrStmt *s = cond != NULL ? new_stmt(l, IR_STMT_IF) : NULL;
  IrStmt *t = s != NULL && effects ? new_stmt(l, IR_STMT_IF) : NULL;
  if (s == NULL || (effects && t == NULL)) return 0;
  s->expr = cond;
  s->body = block_of(yes);
  s->otherwise = block_of(no);
  if (t != NULL) {
    t->expr = cond;
    t->body = block_of(fx_yes);
    t->otherwise = block_of(fx_no);
  }
  return push(l, b, s) && (t == NULL || push(l, fx, t));
}

static const IrExpr *ir_u256_max(Low *l) {
  IrExpr *e = new_expr(l, IR_EXPR_WORD);
  unsigned char *w = e != NULL ? low_alloc(l, sizeof(Word)) : NULL;
  if (w == NULL) return NULL;
  memset(w, 0xff, sizeof(Word));
  e->word = w;
  return e;
}

typedef struct OptCont OptCont;
struct OptCont {
  int (*on_none)(Low *l, Stmts *b, Stmts *fx, const OptCont *k);
  int (*on_some)(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k);
  const Value *arg0;
  const Value *arg1;
  uint32_t local;
  const OptCont *next;
  const char *where;
  /* A Sum value (S4 U10): inl gives on_left, inr gives on_some. NULL when
     the value is an Option; then inl and inr give REFUSE_LOWER. */
  int (*on_left)(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k);
};

static int lower_option(Low *l, Stmts *b, Stmts *fx, const Value *opt, const OptCont *k);

static int opt_bind_none(Low *l, Stmts *b, Stmts *fx, const OptCont *k) {
  return k->next->on_none(l, b, fx, k->next);
}

static int opt_bind_some(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *next = apply_value(l->m, k->arg0, payload);
  return next != NULL && lower_option(l, b, fx, next, k->next);
}

static int opt_map_some(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *mapped = apply_value(l->m, k->arg0, payload);
  return mapped != NULL && k->next->on_some(l, b, fx, mapped, k->next);
}

static int opt_elim_none(Low *l, Stmts *b, Stmts *fx, const OptCont *k) {
  return lower_option(l, b, fx, k->arg0, k->next);
}

static int opt_elim_some(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *next = apply_value(l->m, k->arg1, payload);
  return next != NULL && lower_option(l, b, fx, next, k->next);
}

/* The scrutinee of either or a Sum elim is a Sum: none is not possible. */
static int opt_sum_none(Low *l, Stmts *b, Stmts *fx, const OptCont *k) {
  (void)b;
  (void)fx;
  return diag_fail(l->m->diag, "REFUSE_LOWER", l->entry, "K4c does not lower none %s", k->where);
}

/* The inl branch of either or a Sum elim: apply ARG0 to the payload. */
static int opt_sum_left(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *next = apply_value(l->m, k->arg0, payload);
  return next != NULL && lower_option(l, b, fx, next, k->next);
}

/* The inl branch of Sum bind or Sum map: forward the refusal to K->next. */
static int opt_sum_bind_left(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  return k->next->on_left(l, b, fx, payload, k->next);
}

/* Lower an Option value OPT by passing its none and some branches into K.
   Handles closed none/some, flagIf, addFits/mulFits, u256AddFits/u256MulFits,
   nonZero, and Option bind/map/option combinators (S1-9, Q-S2-3). When K has
   on_left, also closed inl/inr (S4 U10). either and Sum elim give their
   branches to K for any K. */
static int lower_option(Low *l, Stmts *b, Stmts *fx, const Value *opt, const OptCont *k) {
  if (opt == NULL) return 0;
  if (is_op(opt, OP_NONE)) return k->on_none(l, b, fx, k);
  if (is_op(opt, OP_SOME) && opt->argc >= 1)
    return k->on_some(l, b, fx, opt->args[opt->argc - 1], k);
  if (k->on_left != NULL && is_op(opt, OP_INL) && opt->argc >= 1)
    return k->on_left(l, b, fx, opt->args[opt->argc - 1], k);
  if (k->on_left != NULL && is_op(opt, OP_INR) && opt->argc >= 1)
    return k->on_some(l, b, fx, opt->args[opt->argc - 1], k);
  if (is_op(opt, OP_FLAG_IF) && opt->argc == 3) {
    const IrExpr *cond = lower_expr(l, b, opt->args[0]);
    Stmts yes = {NULL, 0, 0}, no = {NULL, 0, 0};
    Stmts fx_yes = {NULL, 0, 0}, fx_no = {NULL, 0, 0};
    if (cond == NULL || !lower_option(l, &yes, fx != NULL ? &fx_yes : NULL, opt->args[1], k)
        || !lower_option(l, &no, fx != NULL ? &fx_no : NULL, opt->args[2], k))
      return 0;
    return emit_if(l, b, fx, cond, &yes, &no, &fx_yes, &fx_no);
  }
  if ((is_op(opt, OP_ADD_FITS_OF) || is_op(opt, OP_MUL_FITS_OF)) && opt->argc == 2) {
    const IrExpr *x = lower_expr(l, b, opt->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, opt->args[1]) : NULL;
    const IrExpr *over = ir_binary(l, opt->op == OP_ADD_FITS_OF ? IR_OP_ADD_CARRY : IR_OP_MUL_CARRY, x, y);
    const Value *fits = over != NULL ? val_make(l->m, OP_FITS, 0, 0, NULL, NULL, NULL) : NULL;
    Stmts no = {NULL, 0, 0}, yes = {NULL, 0, 0};
    Stmts fx_no = {NULL, 0, 0}, fx_yes = {NULL, 0, 0};
    if (fits == NULL || !k->on_none(l, &no, fx != NULL ? &fx_no : NULL, k)
        || !k->on_some(l, &yes, fx != NULL ? &fx_yes : NULL, fits, k))
      return 0;
    return emit_if(l, b, fx, over, &no, &yes, &fx_no, &fx_yes);
  }
  if (is_op(opt, OP_U256_ADD_FITS_OF) && opt->argc == 2) {
    const IrExpr *x = ir_set(l, b, lower_expr(l, b, opt->args[0]));
    const IrExpr *y = x != NULL ? lower_expr(l, b, opt->args[1]) : NULL;
    const IrExpr *over = ir_binary(l, IR_OP_LT, ir_binary(l, IR_OP_WORD_ADD, x, y), x);
    const Value *fits = over != NULL ? val_make(l->m, OP_FITS, 0, 0, NULL, NULL, NULL) : NULL;
    Stmts no = {NULL, 0, 0}, yes = {NULL, 0, 0};
    Stmts fx_no = {NULL, 0, 0}, fx_yes = {NULL, 0, 0};
    if (fits == NULL || !k->on_none(l, &no, fx != NULL ? &fx_no : NULL, k)
        || !k->on_some(l, &yes, fx != NULL ? &fx_yes : NULL, fits, k))
      return 0;
    return emit_if(l, b, fx, over, &no, &yes, &fx_no, &fx_yes);
  }
  if (is_op(opt, OP_U256_MUL_FITS_OF) && opt->argc == 2) {
    const IrExpr *x = ir_set(l, b, lower_expr(l, b, opt->args[0]));
    const IrExpr *y = x != NULL ? ir_set(l, b, lower_expr(l, b, opt->args[1])) : NULL;
    const IrExpr *max = y != NULL ? ir_u256_max(l) : NULL;
    uint32_t ok_loc = l->locals++;
    Stmts nz = {NULL, 0, 0}, z = {NULL, 0, 0};
    Stmts yes = {NULL, 0, 0}, no = {NULL, 0, 0};
    Stmts fx_yes = {NULL, 0, 0}, fx_no = {NULL, 0, 0};
    if (max == NULL
        || !push_set(l, &nz, ok_loc, ir_binary(l, IR_OP_LE, y, ir_binary(l, IR_OP_DIV, max, x)))
        || !push_set(l, &z, ok_loc, ir_const(l, 1))
        || !emit_if(l, b, NULL, x, &nz, &z, NULL, NULL))
      return 0;
    const Value *fits = val_make(l->m, OP_FITS, 0, 0, NULL, NULL, NULL);
    if (fits == NULL || !k->on_some(l, &yes, fx != NULL ? &fx_yes : NULL, fits, k)
        || !k->on_none(l, &no, fx != NULL ? &fx_no : NULL, k))
      return 0;
    return emit_if(l, b, fx, ir_local(l, ok_loc), &yes, &no, &fx_yes, &fx_no);
  }
  if (is_op(opt, OP_NONZERO_OF) && opt->argc == 1) {
    uint32_t loc = l->locals++;
    if (!push_set(l, b, loc, lower_expr(l, b, opt->args[0]))) return 0;
    const Value *nv = val_var(l->m, loc + 2u);
    Stmts yes = {NULL, 0, 0}, no = {NULL, 0, 0};
    Stmts fx_yes = {NULL, 0, 0}, fx_no = {NULL, 0, 0};
    if (nv == NULL || !k->on_some(l, &yes, fx != NULL ? &fx_yes : NULL, nv, k)
        || !k->on_none(l, &no, fx != NULL ? &fx_no : NULL, k))
      return 0;
    return emit_if(l, b, fx, ir_local(l, loc), &yes, &no, &fx_yes, &fx_no);
  }
  if (is_op(opt, OP_BIND) && opt->inst == CARRIER_OPTION && opt->argc == 2) {
    OptCont inner = {opt_bind_none, opt_bind_some, opt->args[1], NULL, 0, k, k->where, NULL};
    return lower_option(l, b, fx, opt->args[0], &inner);
  }
  if (is_op(opt, OP_MAP) && opt->inst == CARRIER_OPTION && opt->argc == 2) {
    OptCont inner = {opt_bind_none, opt_map_some, opt->args[0], NULL, 0, k, k->where, NULL};
    return lower_option(l, b, fx, opt->args[1], &inner);
  }
  if (k->on_left != NULL && is_op(opt, OP_BIND) && opt->inst == CARRIER_SUM && opt->argc == 2) {
    OptCont inner = {opt_sum_none, opt_bind_some, opt->args[1], NULL, 0, k, k->where, opt_sum_bind_left};
    return lower_option(l, b, fx, opt->args[0], &inner);
  }
  if (k->on_left != NULL && is_op(opt, OP_MAP) && opt->inst == CARRIER_SUM && opt->argc == 2) {
    OptCont inner = {opt_sum_none, opt_map_some, opt->args[0], NULL, 0, k, k->where, opt_sum_bind_left};
    return lower_option(l, b, fx, opt->args[1], &inner);
  }
  if (is_op(opt, OP_OPTION_ELIM) && opt->argc == 3) {
    OptCont inner = {opt_elim_none, opt_elim_some, opt->args[0], opt->args[1], 0, k, k->where, NULL};
    return lower_option(l, b, fx, opt->args[2], &inner);
  }
  if (is_op(opt, OP_EITHER) && opt->argc == 3) { /* either f g s */
    OptCont inner = {opt_sum_none, opt_elim_some, opt->args[0], opt->args[1], 0, k, k->where, opt_sum_left};
    return lower_option(l, b, fx, opt->args[2], &inner);
  }
  if (is_op(opt, OP_ELIM) && opt->inst == 2u && opt->field == 0u && opt->argc == 4) { /* elim P f g s */
    OptCont inner = {opt_sum_none, opt_elim_some, opt->args[1], opt->args[2], 0, k, k->where, opt_sum_left};
    return lower_option(l, b, fx, opt->args[3], &inner);
  }
  return refuse(l, opt, k->where);
}

static int require_u64_time(Low *l, const Value *v, const char *where);

static int opt_expr_none(Low *l, Stmts *b, Stmts *fx, const OptCont *k) {
  (void)fx;
  return require_u64_time(l, k->arg0, "at a 64-bit Time boundary")
         && push_set(l, b, k->local, lower_expr(l, b, k->arg0));
}

static int opt_expr_some(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  (void)fx;
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *body = apply_value(l->m, k->arg1, payload);
  return body != NULL && require_u64_time(l, body, "at a 64-bit Time boundary")
         && push_set(l, b, k->local, lower_expr(l, b, body));
}

/* option at a word position: branch on the Option into one result local. */
static const IrExpr *lower_option_value(Low *l, Stmts *b, const Value *v) {
  uint32_t local = l->locals++;
  OptCont k = {opt_expr_none, opt_expr_some, v->args[0], v->args[1], local, NULL, "at a word position", NULL};
  return lower_option(l, b, NULL, v->args[2], &k) ? ir_local(l, local) : NULL;
}

/* fold F Z over the List FIELD. Element j of n is at BASE + (n-1-j) (C-c9-1),
   thus the scan k = 0 to n-1 gives the right fold: acc := F (word at BASE + k)
   acc. The step is F applied to the levels of the locals X and ACC (F-c12-1).
   No value can trap (S1-9), so eager evaluation of Z and F is sound. */
static const IrExpr *lower_fold(Low *l, Stmts *b, const Value *v, uint32_t field) {
  Stmts init = {NULL, 0, 0}, body = {NULL, 0, 0};
  const IrExpr *base = list_base(l, field);
  uint32_t acc = l->locals++, k = l->locals++, x = l->locals++;
  if (base == NULL || !require_u64_time(l, v->args[1], "as a fold accumulator") ||
      !push_set(l, &init, acc, lower_expr(l, &init, v->args[1])) ||
      !push_set(l, &init, k, ir_const(l, 0)))
    return NULL;
  if (!push_set(l, &body, x, ir_sload(l, ir_binary(l, IR_OP_WORD_ADD, base, ir_local(l, k))))) return NULL;
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *fx = apply_value(l->m, v->args[0], val_var(l->m, x + 2u));
  const Value *step = fx != NULL ? apply_value(l->m, fx, val_var(l->m, acc + 2u)) : NULL;
  if (!require_u64_time(l, step, "as a fold step result") || !push_set(l, &body, acc, lower_expr(l, &body, step)))
    return NULL;
  if (!push_set(l, &body, k, ir_binary(l, IR_OP_WORD_ADD, ir_local(l, k), ir_const(l, 1)))) return NULL;
  for (size_t i = 0; i < init.count; i++)
    if (!push(l, b, init.items[i])) return NULL;
  IrStmt *s = new_stmt(l, IR_STMT_REPEAT);
  if (s == NULL) return NULL;
  s->counter = l->locals++;
  s->expr = ir_sload(l, ir_const(l, field));
  s->body = block_of(&body);
  return push(l, b, s) ? ir_local(l, acc) : NULL;
}

/* Upper bound on a Time residual in multiples of (2^64 - 1). 1 means proven
   <= UINT64_MAX; <= TIME_SCALE_MAX (1000) means exact 256-bit EVM ADD cannot
   wrap; TIME_SCALE_UNBOUNDED refuses lowering. */
enum { TIME_SCALE_MAX = 1000u, TIME_SCALE_UNBOUNDED = 1001u, TIME_SCALE_BUDGET = 4096u };

static uint32_t time_scale_step(const Machine *m, const Value *v, uint32_t depth, uint32_t *budget) {
  if (v == NULL || depth > 256u || *budget == 0u) return TIME_SCALE_UNBOUNDED;
  (*budget)--;
  if (v->kind == VAL_TIME || v->kind == VAL_NAT || v->kind == VAL_WORD || v->kind == VAL_VAR) return 1u;
  if (m->has_time && val_is(v, OP_CTOR) && v->inst == m->time_zero && v->argc == 0u) return 1u;
  if (m->has_time && val_is(v, OP_CTOR) && v->inst == m->time_succ && v->argc == 1u) {
    uint32_t s = time_scale_step(m, v->args[0], depth + 1u, budget);
    return s >= TIME_SCALE_MAX ? TIME_SCALE_UNBOUNDED : s + 1u;
  }
  if (is_op(v, OP_TIME_OP)) {
    if (v->inst >= (uint32_t)TIME_OP_COUNT || v->argc != time_op_arity((TimeOp)v->inst)) return TIME_SCALE_UNBOUNDED;
    switch ((TimeOp)v->inst) {
    case TIME_OF:
    case TIME_IS_ZERO:
    case TIME_LE:
    case TIME_LT:
    case TIME_EQ:
      return 1u;
    case TIME_PRED:
    case TIME_SUB:
      return time_scale_step(m, v->args[0], depth + 1u, budget);
    case TIME_ADD: {
      uint32_t sa = time_scale_step(m, v->args[0], depth + 1u, budget);
      if (sa > TIME_SCALE_MAX) return TIME_SCALE_UNBOUNDED;
      uint32_t sb = time_scale_step(m, v->args[1], depth + 1u, budget);
      return sb > TIME_SCALE_MAX || sa + sb > TIME_SCALE_MAX ? TIME_SCALE_UNBOUNDED : sa + sb;
    }
    case TIME_MIN: {
      uint32_t sa = time_scale_step(m, v->args[0], depth + 1u, budget);
      if (*budget == 0u) return TIME_SCALE_UNBOUNDED;
      uint32_t sb = time_scale_step(m, v->args[1], depth + 1u, budget);
      if (*budget == 0u) return TIME_SCALE_UNBOUNDED;
      return sa < sb ? sa : sb;
    }
    case TIME_MAX: {
      uint32_t sa = time_scale_step(m, v->args[0], depth + 1u, budget);
      if (sa > TIME_SCALE_MAX) return TIME_SCALE_UNBOUNDED;
      uint32_t sb = time_scale_step(m, v->args[1], depth + 1u, budget);
      return sa > sb ? sa : sb;
    }
    case TIME_CLAMP: {
      uint32_t slo = time_scale_step(m, v->args[0], depth + 1u, budget);
      if (*budget == 0u) return TIME_SCALE_UNBOUNDED;
      uint32_t shi = time_scale_step(m, v->args[1], depth + 1u, budget);
      if (*budget == 0u) return TIME_SCALE_UNBOUNDED;
      uint32_t st = time_scale_step(m, v->args[2], depth + 1u, budget);
      if (*budget == 0u) return TIME_SCALE_UNBOUNDED;
      uint32_t mx = slo > st ? slo : st;
      return shi < mx ? shi : mx;
    }
    case TIME_ADD_CAP: {
      uint32_t sa = time_scale_step(m, v->args[1], depth + 1u, budget);
      if (sa > TIME_SCALE_MAX) return TIME_SCALE_UNBOUNDED;
      uint32_t sb = time_scale_step(m, v->args[2], depth + 1u, budget);
      if (sb > TIME_SCALE_MAX || sa + sb > TIME_SCALE_MAX) return TIME_SCALE_UNBOUNDED;
      return time_scale_step(m, v->args[0], depth + 1u, budget);
    }
    case TIME_OP_COUNT:
      return TIME_SCALE_UNBOUNDED;
    }
  }
  if (is_op(v, OP_FLAG_IF) && v->argc == 3u) {
    uint32_t s1 = time_scale_step(m, v->args[1], depth + 1u, budget);
    if (s1 > TIME_SCALE_MAX) return TIME_SCALE_UNBOUNDED;
    uint32_t s2 = time_scale_step(m, v->args[2], depth + 1u, budget);
    return s1 > s2 ? s1 : s2;
  }
  return 1u;
}

static uint32_t time_scale(const Machine *m, const Value *v) {
  uint32_t budget = TIME_SCALE_BUDGET;
  return time_scale_step(m, v, 0u, &budget);
}

static int require_u64_time(Low *l, const Value *v, const char *where) {
  if (v != NULL && time_scale(l->m, v) > 1u)
    return diag_fail(l->m->diag, "REFUSE_LOWER", l->entry,
                     "unbounded Time expression (tsucc/timeAdd) cannot cross %s; bound with timeMin, timeClamp, timeSuccSat or timeAddSat",
                     where);
  return 1;
}

/* O(1) lowering of accelerated Time operations (S4 U5, Q-S4-5a): exact 256-bit
   EVM arithmetic on bounded intermediates (scale <= TIME_SCALE_MAX); explicit
   timeAddCap/timeMin/timeClamp bound outputs to 64-bit ABI words without
   unsound saturation. Run-time fold/elim on Time stays unlowered. */
static const IrExpr *lower_time_op(Low *l, Stmts *b, const Value *v) {
  if (v->inst >= (uint32_t)TIME_OP_COUNT || v->argc != time_op_arity((TimeOp)v->inst))
    return refuse(l, v, "at a word position"), NULL;
  switch ((TimeOp)v->inst) {
  case TIME_PRED:
    return ir_binary(l, IR_OP_SUB, lower_expr(l, b, v->args[0]), ir_const(l, 1));
  case TIME_IS_ZERO:
    return ir_binary(l, IR_OP_EQ, lower_expr(l, b, v->args[0]), ir_const(l, 0));
  case TIME_OF:
    return lower_expr(l, b, v->args[0]);
  case TIME_ADD: {
    if (time_scale(l->m, v) > TIME_SCALE_MAX)
      return refuse(l, v, "(Time addition depth exceeds exact 256-bit bound)"), NULL;
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return y != NULL ? ir_binary(l, IR_OP_WORD_ADD, x, y) : NULL;
  }
  case TIME_SUB: {
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return ir_binary(l, IR_OP_SUB, x, y);
  }
  case TIME_LE: {
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return ir_binary(l, IR_OP_LE, x, y);
  }
  case TIME_LT: {
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return ir_binary(l, IR_OP_LT, x, y);
  }
  case TIME_EQ: {
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return ir_binary(l, IR_OP_EQ, x, y);
  }
  case TIME_MIN: {
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return ir_binary(l, IR_OP_MIN, x, y);
  }
  case TIME_MAX: {
    const IrExpr *x = ir_set(l, b, lower_expr(l, b, v->args[0]));
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    return y != NULL ? ir_binary(l, IR_OP_WORD_ADD, x, ir_binary(l, IR_OP_SUB, y, x)) : NULL;
  }
  case TIME_CLAMP: {
    const IrExpr *lo = ir_set(l, b, lower_expr(l, b, v->args[0]));
    const IrExpr *hi = lo != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    const IrExpr *t = hi != NULL ? lower_expr(l, b, v->args[2]) : NULL;
    const IrExpr *mx = t != NULL ? ir_binary(l, IR_OP_WORD_ADD, lo, ir_binary(l, IR_OP_SUB, t, lo)) : NULL;
    return mx != NULL ? ir_binary(l, IR_OP_MIN, hi, mx) : NULL;
  }
  case TIME_ADD_CAP: {
    if (time_scale(l->m, v) > TIME_SCALE_MAX)
      return refuse(l, v, "(Time addition depth exceeds exact 256-bit bound)"), NULL;
    const IrExpr *cap = lower_expr(l, b, v->args[0]);
    const IrExpr *x = cap != NULL ? lower_expr(l, b, v->args[1]) : NULL;
    const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[2]) : NULL;
    return y != NULL ? ir_binary(l, IR_OP_MIN, ir_binary(l, IR_OP_WORD_ADD, x, y), cap) : NULL;
  }
  case TIME_OP_COUNT:
    break;
  }
  return refuse(l, v, "at a word position"), NULL;
}

static const IrExpr *lower_expr(Low *l, Stmts *b, const Value *v) {
  uint32_t f;
  if (v != NULL && (v->kind == VAL_NAT || v->kind == VAL_TIME)) return ir_const(l, v->nat);
  if (val_is(v, OP_FLAG_YES) || val_is(v, OP_FLAG_NO)) return ir_const(l, (uint64_t)val_is(v, OP_FLAG_YES));
  if (val_is(v, OP_FITS)) return ir_const(l, 0);
  if (l->m->has_time && val_is(v, OP_CTOR) && v->inst == l->m->time_zero && v->argc == 0) return ir_const(l, 0);
  if (l->m->has_time && val_is(v, OP_CTOR) && v->inst == l->m->time_succ && v->argc == 1) {
    if (time_scale(l->m, v) > TIME_SCALE_MAX)
      return refuse(l, v, "(Time successor depth exceeds exact 256-bit bound)"), NULL;
    const IrExpr *x = lower_expr(l, b, v->args[0]);
    return x != NULL ? ir_binary(l, IR_OP_WORD_ADD, x, ir_const(l, 1)) : NULL;
  }
  if (is_op(v, OP_TIME_OP)) return lower_time_op(l, b, v);
  if (v != NULL && v->kind == VAL_WORD) {
    IrExpr *e = new_expr(l, IR_EXPR_WORD);
    unsigned char *w = e != NULL ? low_alloc(l, sizeof(Word)) : NULL;
    if (w == NULL || !word_of(v, w)) return NULL;
    e->word = w;
    return e;
  }
  if (v != NULL && v->kind == VAL_VAR && v->nat >= 2u) return ir_local(l, (uint32_t)v->nat - 2u);
  if (field_of(v, 1u, &f) && form_at(l, f) == FORM_WORD) return ir_sload(l, ir_const(l, f));
  if (field_of(v, 0u, &f) && l->env != NULL && f < l->env->field_count) {
    const char *name = l->env->fields[f].name;
    IrExpr *e = strcmp(name, "now") == 0 || strcmp(name, "caller") == 0 ? new_expr(l, IR_EXPR_ENV) : NULL;
    if (e != NULL) e->field = strcmp(name, "now") == 0 ? IR_ENV_NOW : IR_ENV_CALLER;
    return e != NULL ? e : (refuse(l, v, "(an Env field that is not now or caller)"), NULL);
  }
  if ((is_op(v, OP_TO_U256) || is_op(v, OP_NONZERO_VALUE)) && v->argc == 1) return lower_expr(l, b, v->args[0]);
  if (is_op(v, OP_KMAP_GET) && v->argc == 3 && field_of(v->args[1], 1u, &f) && form_at(l, f) == FORM_MAP) {
    if (!require_u64_time(l, v->args[2], "as a Map key")) return NULL;
    const IrExpr *key = lower_expr(l, b, v->args[2]);
    return ir_sload(l, ir_binary(l, IR_OP_KECCAK, key, key != NULL ? ir_const(l, f) : NULL));
  }
  if (is_op(v, OP_FLAG_IF) && v->argc == 3) return lower_if_value(l, b, v);
  if (is_op(v, OP_OPTION_ELIM) && v->argc == 3) return lower_option_value(l, b, v);
  if (is_op(v, OP_FOLD_LIST) && v->argc == 3 && field_of(v->args[2], 1u, &f) && form_at(l, f) == FORM_LIST)
    return lower_fold(l, b, v, f);
  for (size_t k = 0; v != NULL && k < sizeof BINARY_OPS / sizeof BINARY_OPS[0]; k++)
    if (is_op(v, BINARY_OPS[k].op) && v->argc == BINARY_OPS[k].argc) {
      const IrExpr *x = lower_expr(l, b, v->args[0]);
      const IrExpr *y = x != NULL ? lower_expr(l, b, v->args[1]) : NULL;
      return ir_binary(l, BINARY_OPS[k].ir, x, y);
    }
  return refuse(l, v, "at a word position"), NULL;
}

static int push_store(Low *l, Stmts *stores, const IrExpr *slot, const IrExpr *value) {
  IrStmt *s = slot != NULL && value != NULL ? new_stmt(l, IR_STMT_SSTORE) : NULL;
  if (s == NULL) return 0;
  s->expr = slot;
  s->value = value;
  return push(l, stores, s);
}

/* A chain of mapSet over the old map FIELD: the inner writes come first. */
static int lower_map_writes(Low *l, Stmts *b, Stmts *stores, const Value *v, uint32_t field) {
  uint32_t f;
  if (field_of(v, 1u, &f) && f == field) return 1;
  if (!is_op(v, OP_KMAP_SET) || v->argc != 4) return refuse(l, v, "as a Map field value (want mapSet over the old field)");
  if (!lower_map_writes(l, b, stores, v->args[1], field)) return 0;
  if (!require_u64_time(l, v->args[2], "as a Map key") || !require_u64_time(l, v->args[3], "as a Map value"))
    return 0;
  const IrExpr *key = ir_set(l, b, lower_expr(l, b, v->args[2]));
  const IrExpr *value = key != NULL ? ir_set(l, b, lower_expr(l, b, v->args[3])) : NULL;
  return value != NULL && push_store(l, stores, ir_binary(l, IR_OP_KECCAK, key, ir_const(l, field)), value);
}

/* 1 when V is a chain of cons that ends at the old List FIELD. */
static int is_list_chain(const Value *v, uint32_t field) {
  uint32_t f;
  if (field_of(v, 1u, &f) && f == field) return 1;
  return is_op(v, OP_CONS) && v->argc == 2 && is_list_chain(v->args[1], field);
}

/* A chain of cons over the old List FIELD (is_list_chain): the inner cons
   comes first. Word k of the chain (k from 0 at the inner cons) goes to
   BASE + N + k, with BASE = keccak256(slot) and N the old length (C-c9-1).
   *COUNT is the next k. */
static int lower_list_writes(Low *l, Stmts *b, Stmts *stores, const Value *v, uint32_t field, const IrExpr *base,
                             const IrExpr *n, uint64_t *count, int must_env_now) {
  uint32_t f;
  uint32_t ef;
  if (field_of(v, 1u, &f) && f == field) return 1;
  if (!lower_list_writes(l, b, stores, v->args[1], field, base, n, count, must_env_now)) return 0;
  if (must_env_now && !(field_of(v->args[0], 0u, &ef) && l->env != NULL && ef < l->env->field_count
                        && strcmp(l->env->fields[ef].name, "now") == 0))
    return refuse(l, v->args[0], "as the first history List head (must be Env.now)");
  if (!require_u64_time(l, v->args[0], "as a List element")) return 0;
  const IrExpr *value = ir_set(l, b, lower_expr(l, b, v->args[0]));
  const IrExpr *at = ir_binary(l, IR_OP_WORD_ADD, n, ir_const(l, (*count)++));
  return value != NULL && push_store(l, stores, ir_binary(l, IR_OP_WORD_ADD, base, at), value);
}

/* A new value of the List FIELD. nil stores the length 0 and keeps the old
   words, which no read reaches (C-c10-1). A cons chain stores its words, then
   the length N + count. The refusal of each other value names the whole
   value, not the tail of the chain (O-c11-1). */
static int lower_list_write(Low *l, Stmts *b, Stmts *stores, const Value *v, uint32_t field, int must_env_now) {
  uint64_t count = 0;
  if (val_is(v, OP_NIL)) {
    if (l->state->fields[field].history)
      return refuse(l, v, "as a history List field value (nil clears history)");
    return push_store(l, stores, ir_const(l, field), ir_const(l, 0));
  }
  if (!is_list_chain(v, field))
    return refuse(l, v, "as a List field value (want cons over the old field, or nil)");
  const IrExpr *base = list_base(l, field);
  const IrExpr *n = base != NULL ? ir_set(l, b, ir_sload(l, ir_const(l, field))) : NULL;
  if (n == NULL || !lower_list_writes(l, b, stores, v, field, base, n, &count, must_env_now)) return 0;
  /* Enforce global LIST_MAX (S4 U12, Q-S4-12): refuse LIST_FULL before any SSTORE. */
  if (count > (uint64_t)LIST_MAX) {
    IrStmt *s = new_stmt(l, IR_STMT_REFUSE);
    if (s != NULL) s->code = IR_REFUSAL_LIST_FULL;
    return push(l, b, s);
  }
  if (count > 0) {
    Stmts yes = {NULL, 0, 0}, no = {NULL, 0, 0};
    IrStmt *r = new_stmt(l, IR_STMT_REFUSE);
    if (r != NULL) r->code = IR_REFUSAL_LIST_FULL;
    const IrExpr *cond = ir_binary(l, IR_OP_LT, ir_const(l, (uint64_t)LIST_MAX - count), n);
    if (!push(l, &yes, r) || !emit_if(l, b, NULL, cond, &yes, &no, NULL, NULL)) return 0;
  }
  return push_store(l, stores, ir_const(l, field), ir_binary(l, IR_OP_WORD_ADD, n, ir_const(l, count)));
}

static int push_all(Low *l, Stmts *b, const Stmts *from) {
  for (size_t k = 0; k < from->count; k++)
    if (!push(l, b, from->items[k])) return 0;
  return 1;
}

/* The state write: force the field words, then the stores, then FX (the LOGs
   of the Out list, C-K4d-2), then STOP. */
static int lower_state_write(Low *l, Stmts *b, const Stmts *fx, const Value *st) {
  Stmts stores = {NULL, 0, 0};
  uint32_t f;
  int seen_hist_list = 0;
  if (st != NULL && st->kind == VAL_VAR && st->nat == 1u)
    return push_all(l, b, fx) && push(l, b, new_stmt(l, IR_STMT_STOP));
  if (!is_op(st, OP_CTOR) || st->argc != l->state->field_count) return refuse(l, st, "as the new state");
  for (uint32_t i = 0; i < st->argc; i++) {
    const Value *v = st->args[i];
    int form = form_at(l, i);
    int first_hist_list = 0;
    if (l->m->diag->set) return 0;
    if (form == FORM_LIST && l->state->fields[i].history) {
      first_hist_list = !seen_hist_list;
      seen_hist_list = 1;
    }
    if (field_of(v, 1u, &f) && f == i) continue;
    if (form == FORM_WORD) {
      if (!require_u64_time(l, v, "as a state field value")) return 0;
      const IrExpr *value = ir_set(l, b, lower_expr(l, b, v));
      if (value == NULL || !push_store(l, &stores, ir_const(l, i), value)) return 0;
    } else if (form == FORM_MAP) {
      if (!lower_map_writes(l, b, &stores, v, i)) return 0;
    } else if (form == FORM_LIST) {
      if (!lower_list_write(l, b, &stores, v, i, first_hist_list)) return 0;
    } else {
      return diag_fail(l->m->diag, "REFUSE_LOWER", l->entry, "the EVM build does not lower a write of the field %s",
                       l->state->fields[i].name);
    }
  }
  return push_all(l, b, &stores) && push_all(l, b, fx) && push(l, b, new_stmt(l, IR_STMT_STOP));
}

/* 1 when V is the prelude constructor emit of Out. emit has no EVM form, thus
   an entry that makes an emit gives REFUSE_LOWER (C-K4c-2). */
static int is_emit(const Low *l, const Value *v) {
  const CtorInfo *c = is_op(v, OP_CTOR) && v->inst < l->m->ctor_count ? &l->m->ctors[v->inst] : NULL;
  return c != NULL && !c->event && c->family < l->m->family_count
         && strcmp(l->m->families[c->family].name, "Out") == 0 && strcmp(c->name, "emit") == 0;
}

/* The name of V when V is the prelude constructor pay or pull of Out, else
   NULL. Each pay or pull becomes one CALL to its token (C-K4d-6). */
static const char *out_call(const Low *l, const Value *v) {
  const CtorInfo *c = is_op(v, OP_CTOR) && v->inst < l->m->ctor_count ? &l->m->ctors[v->inst] : NULL;
  return c != NULL && !c->event && c->family < l->m->family_count
         && strcmp(l->m->families[c->family].name, "Out") == 0
         && (strcmp(c->name, "pay") == 0 || strcmp(c->name, "pull") == 0) ? c->name : NULL;
}

static IrScalar scalar_of(const Value *t);

/* An event in the OUT list (C-K4-13): force each field word into B, then put
   one LOG with the signature of the event and the field words into FX. */
static int lower_log(Low *l, Stmts *b, Stmts *fx, const CtorInfo *c, const Value *v) {
  const IrExpr **fields = low_alloc(l, (v->argc + 1u) * sizeof *fields);
  IrScalar *types = fields != NULL ? low_alloc(l, (v->argc + 1u) * sizeof *types) : NULL;
  if (types == NULL) return 0;
  for (uint32_t i = 0; i < v->argc; i++) {
    const Value *ft;
    if (!require_u64_time(l, v->args[i], "as an event field")) return 0;
    fields[i] = ir_set(l, b, lower_expr(l, b, v->args[i]));
    if (fields[i] == NULL) return 0;
    ft = field_type(l->m, c, i);
    if (ft == NULL) return 0;
    types[i] = scalar_of(ft);
  }
  IrStmt *s = new_stmt(l, IR_STMT_LOG);
  if (s == NULL) return 0;
  s->name = c->name;
  s->types = types;
  s->fields = fields;
  s->field_count = v->argc;
  return push(l, fx, s);
}

/* A pay or a pull in the OUT list (C-K4d-6): force the token word (field 0)
   and each argument word into B, then put one CALL into FX. pay =
   transfer(payTo, payAmount), pull = transferFrom(pullFrom, pullTo,
   pullAmount); the contract is the sender (C-K4-14). */
static int lower_call(Low *l, Stmts *b, Stmts *fx, const CtorInfo *c, const Value *v) {
  const IrExpr **fields = v->argc > 1u ? low_alloc(l, v->argc * sizeof *fields) : NULL;
  IrScalar *types = fields != NULL ? low_alloc(l, v->argc * sizeof *types) : NULL;
  const IrExpr *token = types != NULL ? ir_set(l, b, lower_expr(l, b, v->args[0])) : NULL;
  if (token == NULL) return 0;
  for (uint32_t i = 1; i < v->argc; i++) {
    const Value *ft;
    if (!require_u64_time(l, v->args[i], "as a call argument")) return 0;
    fields[i - 1u] = ir_set(l, b, lower_expr(l, b, v->args[i]));
    if (fields[i - 1u] == NULL) return 0;
    ft = field_type(l->m, c, i);
    if (ft == NULL) return 0;
    types[i - 1u] = scalar_of(ft);
  }
  IrStmt *s = new_stmt(l, IR_STMT_CALL);
  if (s == NULL) return 0;
  s->name = strcmp(c->name, "pay") == 0 ? "transfer" : "transferFrom";
  s->expr = token;
  s->types = types;
  s->fields = fields;
  s->field_count = v->argc - 1u;
  return push(l, fx, s);
}

static int lower_out_words(Low *l, Stmts *b, Stmts *fx, const Value *v);

static int opt_out_none(Low *l, Stmts *b, Stmts *fx, const OptCont *k) {
  return lower_out_words(l, b, fx, k->arg0);
}

static int opt_out_some(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  l->m->fuel = EVAL_FUEL_STEPS;
  const Value *body = apply_value(l->m, k->arg1, payload);
  return body != NULL && lower_out_words(l, b, fx, body);
}

/* Force the words of the outputs into B before any state store, and put one
   LOG for each event and one CALL for each pay or pull into FX, in the order
   of the list (C-K4-13, C-K4d-6). The caller pushes FX after the state write
   (C-K4d-2). Keep flagIf and option branches lazy, including at List
   positions and within event fields. */
static int lower_out_words(Low *l, Stmts *b, Stmts *fx, const Value *v) {
  uint32_t field;
  const CtorInfo *c = is_op(v, OP_CTOR) && v->inst < l->m->ctor_count ? &l->m->ctors[v->inst] : NULL;
  const char *call = out_call(l, v);
  if (val_is(v, OP_NIL)) return 1;
  if (is_emit(l, v))
    return diag_fail(l->m->diag, "REFUSE_LOWER", l->entry, "emit has no EVM form; use a named event");
  if (call != NULL) return lower_call(l, b, fx, c, v);
  if (c != NULL && c->event) return lower_log(l, b, fx, c, v);
  if (is_op(v, OP_FLAG_IF) && v->argc == 3) {
    /* With effects in a branch, the condition goes into a local: FX tests it
       again after the state write, which can change a storage word in it. */
    const IrExpr *cond = lower_expr(l, b, v->args[0]);
    Stmts yes = {NULL, 0, 0};
    Stmts no = {NULL, 0, 0};
    Stmts fx_yes = {NULL, 0, 0};
    Stmts fx_no = {NULL, 0, 0};
    if (cond == NULL || !lower_out_words(l, &yes, &fx_yes, v->args[1])
        || !lower_out_words(l, &no, &fx_no, v->args[2]))
      return 0;
    return emit_if(l, b, fx, cond, &yes, &no, &fx_yes, &fx_no);
  }
  if (is_op(v, OP_OPTION_ELIM) && v->argc == 3) {
    OptCont k = {opt_out_none, opt_out_some, v->args[0], v->args[1], 0, NULL, "in the output list", NULL};
    return lower_option(l, b, fx, v->args[2], &k);
  }
  if (is_op(v, OP_CONS) || is_op(v, OP_CTOR)) {
    for (uint32_t i = 0; i < v->argc; i++)
      if (!lower_out_words(l, b, fx, v->args[i])) return 0;
    return 1;
  }
  /* A stored List contains words that were already forced when stored. */
  if (field_of(v, 1u, &field) && form_at(l, field) == FORM_LIST) return 1;
  return ir_set(l, b, lower_expr(l, b, v)) != NULL;
}

static int opt_result_none(Low *l, Stmts *b, Stmts *fx, const OptCont *k) {
  (void)fx;
  (void)k;
  IrStmt *s = new_stmt(l, IR_STMT_REFUSE);
  if (s != NULL) s->code = IR_REFUSAL_NONE; /* Q-S4-10: Option none */
  return push(l, b, s);
}

static int opt_result_some(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  (void)fx;
  (void)k;
  if (is_op(payload, OP_PAIR) && payload->argc == 2) {
    Stmts out_fx = {NULL, 0, 0};
    return lower_out_words(l, b, &out_fx, payload->args[1])
           && lower_state_write(l, b, &out_fx, payload->args[0]);
  }
  return refuse(l, payload, "as an entry result");
}

/* A Sum Refusal entry result (S4 U10, Q-S4-9, Q-S4-10): inl of the guest
   Refusal constructor i stops the call with code REFUSAL_CODE_BASE + i. */
static int opt_result_left(Low *l, Stmts *b, Stmts *fx, const Value *payload, const OptCont *k) {
  uint32_t code = 0;
  (void)fx;
  if (is_op(payload, OP_FLAG_IF) && payload->argc == 3) {
    const IrExpr *cond = lower_expr(l, b, payload->args[0]);
    Stmts yes = {NULL, 0, 0}, no = {NULL, 0, 0};
    if (cond == NULL || !opt_result_left(l, &yes, NULL, payload->args[1], k)
        || !opt_result_left(l, &no, NULL, payload->args[2], k))
      return 0;
    return emit_if(l, b, NULL, cond, &yes, &no, NULL, NULL);
  }
  if (!is_op(payload, OP_CTOR) || !refusal_ctor_code(l->m, payload->inst, &code))
    return refuse(l, payload, k->where);
  IrStmt *s = new_stmt(l, IR_STMT_REFUSE);
  if (s != NULL) s->code = code;
  return push(l, b, s);
}

static int lower_result(Low *l, Stmts *b, const Value *v) {
  OptCont k = {opt_result_none, opt_result_some, NULL, NULL, 0, NULL, "as an entry result", opt_result_left};
  return lower_option(l, b, NULL, v, &k);
}

/* A view body (C-K4-10) is one word and writes no state: the block returns
   the word. */
static int lower_view(Low *l, Stmts *b, const Value *v) {
  if (!require_u64_time(l, v, "as a view result")) return 0;
  const IrExpr *x = lower_expr(l, b, v);
  IrStmt *s = x != NULL ? new_stmt(l, IR_STMT_RETURN) : NULL;
  if (s == NULL) return 0;
  s->expr = x;
  return push(l, b, s);
}

static IrScalar scalar_of(const Value *t) {
  return val_is(t, OP_FLAG) ? IR_SCALAR_FLAG
         : val_is(t, OP_U256) ? IR_SCALAR_U256
         : val_is(t, OP_ADDR) ? IR_SCALAR_ADDR
         : val_is(t, OP_BYTES32) ? IR_SCALAR_BYTES32
         : IR_SCALAR_NAT;
}

/* PROGRAM gets one IrFunc for each entry and each view (C-K4-10). KINDS, when
   it is not NULL, gets "entry" or "view" for each IrFunc. Returns 1, or 0
   after a diagnostic. */
static int lower_entries(Machine *m, const CtorInfo *ci, IrProgram *program, const char **kinds) {
  uint32_t env = family_named(m, "Env");
  uint32_t out = family_named(m, "Out");
  IrFunc *funcs = m->def_count > 0 ? arena_alloc(m->arena, m->def_count * sizeof *funcs) : NULL;
  size_t n = 0;
  if (m->def_count > 0 && funcs == NULL) return diag_fail(m->diag, "OOM", NULL, "out of memory");
  for (uint32_t i = 0; i < m->def_count; i++) {
    Residual r;
    int role = residualize(m, env, out, i, &r);
    if (role < 0) return 0;
    if (role == 0) continue;
    Low l = {m, ci, env < m->family_count ? &m->ctors[m->families[env].first_ctor] : NULL, r.arg_count, m->defs[i].name};
    Stmts b = {NULL, 0, 0};
    IrScalar *params = r.arg_count > 0 ? low_alloc(&l, r.arg_count * sizeof *params) : NULL;
    m->lower_time = 1;
    int lowered = !(r.arg_count > 0 && params == NULL)
                  && (role == 2 ? lower_view(&l, &b, r.body) : lower_result(&l, &b, r.body));
    m->lower_time = 0;
    if (!lowered) return 0;
    for (uint32_t k = 0; k < r.arg_count; k++) params[k] = scalar_of(r.arg_types[k]);
    IrScalar result = role == 2 ? scalar_of(r.result) : IR_SCALAR_NAT;
    IrFunc func = {m->defs[i].name, params, r.arg_count, result, l.locals, block_of(&b)};
    if (kinds != NULL) kinds[n] = role == 2 ? "view" : "entry";
    funcs[n++] = func;
  }
  program->funcs = funcs;
  program->func_count = n;
  return 1;
}

/* Checks that M has a state and def init : State, with word, List and Map
   fields only. CI_OUT gets the state constructor and INIT_OUT the index of
   init. Returns 0, or 1 after a diagnostic. */
static int lower_state_ctor(Machine *m, const CtorInfo **ci_out, uint32_t *init_out) {
  uint32_t init = m->def_count;
  for (uint32_t i = 0; i < m->def_count; i++)
    if (strcmp(m->defs[i].name, "init") == 0) init = i;
  m->def = "init";
  m->fuel = EVAL_FUEL_STEPS;
  if (!m->has_state || init == m->def_count)
    return diag_fail(m->diag, "REFUSE_LOWER", NULL, "a build needs a state and def init : State") + 1;
  const Value *type = m->defs[init].type;
  if (type != NULL && type->kind == VAL_PI)
    return diag_fail(m->diag, "REFUSE_LOWER", "init", "init has arguments; K4a does not read constructor arguments") + 1;
  if (!val_is(type, OP_FAMILY) || type->inst != m->state_family)
    return diag_fail(m->diag, "REFUSE_LOWER", "init", "the type of init is not the state") + 1;
  const CtorInfo *ci = &m->ctors[m->families[m->state_family].first_ctor];
  for (uint32_t i = 0; i < ci->field_count; i++) {
    const Value *t = field_type(m, ci, i);
    if (t == NULL) return 1;
    if (form_of(m, t) == FORM_NONE)
      return diag_fail(m->diag, "REFUSE_LOWER", ci->fields[i].name,
                       "K4a stores only words (Nat, Flag, U256, Addr, Bytes32, Time), Lists of words and Maps of words; the field is %s",
                       form_name(t)) + 1;
  }
  *ci_out = ci;
  *init_out = init;
  return 0;
}

/* Shared lowering of the functions and closed initial storage for build
   and ABI output. Returns 0, or 1 after a diagnostic. */
static int lower_contract(Machine *m, IrProgram *program, const char **kinds, Pairs *pairs) {
  const CtorInfo *ci = NULL;
  uint32_t init = 0;
  int refused = lower_state_ctor(m, &ci, &init);
  if (refused != 0) return refused;
  if (!lower_entries(m, ci, program, kinds)) return 1;
  m->def = "init";
  m->fuel = EVAL_FUEL_STEPS;
  const Value *state = def_value(m, init);
  if (state == NULL) return 1;
  if (!val_is(state, OP_CTOR) || state->argc != ci->field_count)
    return diag_fail(m->diag, "REFUSE_LOWER", "init", "the value of init is not a closed state") + 1;
  if (!lower_state(m, ci, state, pairs)) return 1;
  pairs->at = pairs->count > 0 ? arena_alloc(m->arena, pairs->count * 64u) : NULL;
  if (pairs->count > 0 && pairs->at == NULL) return diag_fail(m->diag, "OOM", NULL, "out of memory") + 1;
  pairs->count = 0;
  if (!lower_state(m, ci, state, pairs)) return 1;
  return m->diag->set ? 1 : 0;
}

/* One item of the JSON ABI (Q-K4-3) for the entry or view NAME of KIND, or
   for the event E (KIND "event"), after INDEX items. The inputs of an entry
   or a view have the name "" (the residual has no argument names); the
   inputs of an event have its field names. */
static EvmBuild abi_json_item(FILE *out, size_t index, const char *kind, const char *name,
                              const IrScalar *types, size_t count, const CtorInfo *e, IrScalar result,
                              uint64_t gas) {
  /* Role 0 is an entry, 1 a view, 2 an event. */
  static const char *const tail_open[] = {",\"outputs\":[]", ",\"outputs\":[{\"name\":\"\",\"type\":\"", ",\"anonymous\":false"};
  static const char *const tail_close[] = {",\"stateMutability\":\"nonpayable\"", "\"}],\"stateMutability\":\"view\"", "}"};
  size_t role = e != NULL ? 2u : (size_t)(strcmp(kind, "view") == 0);
  fprintf(out, "%s{\"type\":\"%s\",\"name\":\"%s\",\"inputs\":[", index == 0 ? "\n" : ",\n",
          role == 2 ? "event" : "function", name);
  for (size_t i = 0; i < count; i++)
    fprintf(out, "%s{\"name\":\"%s\",\"type\":\"%s\"%s}", i == 0 ? "" : ",", role == 2 ? e->fields[i].name : "",
            evm_abi_type(types[i]), role == 2 ? ",\"indexed\":false" : "");
  fprintf(out, "]%s%s%s", tail_open[role], role == 1 ? evm_abi_type(result) : "", tail_close[role]);
  if (role != 2) fprintf(out, ",\"gas\":%llu}", (unsigned long long)gas);
  return ferror(out) ? EVM_BUILD_WRITE : EVM_BUILD_OK;
}

/* `langc abi` (C-K4-16): one line for each entry and view in source order,
   then one line for each event in declaration order. With JSON, one
   Solidity JSON ABI array of the same items in the same order (Q-K4-3),
   followed by the Refusal(uint256) custom error item (Q-S4-9).
   Validate the full creation code before writing any output. */
int lower_abi(Machine *m, FILE *out, int json) {
  const char **kinds = m->def_count > 0 ? arena_alloc(m->arena, m->def_count * sizeof *kinds) : NULL;
  IrProgram program = {NULL, 0};
  Pairs pairs = {NULL, 0};
  if (m->def_count > 0 && kinds == NULL) return build_status(m, EVM_BUILD_OOM);
  int refused = lower_contract(m, &program, kinds, &pairs);
  if (refused != 0) return refused;
  EvmBuild checked = evm_build(&program, (const unsigned char (*)[64])pairs.at, pairs.count, TARGET_PART_MAIN, NULL);
  if (checked != EVM_BUILD_OK) return build_status(m, checked);
  size_t index = 0;
  if (json) fputc('[', out);
  for (size_t k = 0; k < program.func_count; k++) {
    const IrFunc *f = &program.funcs[k];
    uint64_t gas = json ? evm_gas_bound(&program, k) : 0u;
    EvmBuild status = json ? abi_json_item(out, index++, kinds[k], f->name, f->params, f->param_count, NULL, f->result, gas)
                           : evm_abi_line(kinds[k], f->name, f->params, f->param_count, out);
    if (status != EVM_BUILD_OK) return build_status(m, status);
  }
  for (uint32_t c = 0; c < m->ctor_count; c++) {
    const CtorInfo *e = &m->ctors[c];
    if (!e->event) continue;
    IrScalar *types = e->field_count > 0 ? arena_alloc(m->arena, e->field_count * sizeof *types) : NULL;
    if (e->field_count > 0 && types == NULL) return build_status(m, EVM_BUILD_OOM);
    for (uint32_t i = 0; i < e->field_count; i++) {
      const Value *ft = field_type(m, e, i);
      if (ft == NULL) return 1;
      types[i] = scalar_of(ft);
    }
    EvmBuild status = json ? abi_json_item(out, index++, "event", e->name, types, e->field_count, e, IR_SCALAR_NAT, 0u)
                           : evm_abi_line("event", e->name, types, e->field_count, out);
    if (status != EVM_BUILD_OK) return build_status(m, status);
  }
  if (json) {
    fprintf(out, "%s{\"type\":\"error\",\"name\":\"Refusal\",\"inputs\":[{\"name\":\"code\",\"type\":\"uint256\"}]}",
            index == 0 ? "\n" : ",\n");
    index++;
    fputs(index == 0 ? "]\n" : "\n]\n", out);
  }
  if (m->diag->set) return 1;
  return ferror(out) ? build_status(m, EVM_BUILD_WRITE) : 0;
}

/* A LowerPair is two words with no padding, so a row of Pairs is a
   LowerPair. The array size is -1 (a compile error) if this is false. */
typedef char lower_pair_is_two_words[sizeof(LowerPair) == 64 ? 1 : -1];

/* S5 U2: one lowering for each target. IS_VIEW comes from the kinds that
   lower_entries writes. */
int lower_contract_into(Machine *m, LowerContract *out) {
  const char **kinds = m->def_count > 0 ? arena_alloc(m->arena, m->def_count * sizeof *kinds) : NULL;
  IrProgram program = {NULL, 0};
  Pairs pairs = {NULL, 0};
  if (m->def_count > 0 && kinds == NULL) return diag_fail(m->diag, "OOM", NULL, "out of memory") + 1;
  int refused = lower_contract(m, &program, kinds, &pairs);
  if (refused != 0) return refused;
  int *is_view = program.func_count > 0 ? arena_alloc(m->arena, program.func_count * sizeof *is_view) : NULL;
  if (program.func_count > 0 && is_view == NULL) return diag_fail(m->diag, "OOM", NULL, "out of memory") + 1;
  for (size_t k = 0; k < program.func_count; k++) is_view[k] = strcmp(kinds[k], "view") == 0;
  out->prog = program;
  out->pairs = (const LowerPair *)pairs.at;
  out->pair_count = pairs.count;
  out->is_view = is_view;
  return 0;
}

/* The lowering runs before the target choice, so a refused program gives
   the same diagnostic for each target (S5 U2, U4, U6). */
int lower_build_target(Machine *m, BuildTarget target, TargetPart part, FILE *out) {
  LowerContract c;
  int refused = lower_contract_into(m, &c);
  if (refused != 0) return refused;
  switch (target) {
    case BUILD_EVM:
      return build_status(m, evm_build(&c.prog, (const unsigned char (*)[64])c.pairs, c.pair_count, part, out));
    case BUILD_WASM:
      return wasm_build(&c, out, m->diag);
    case BUILD_ESM:
      return esm_build(&c, out, m->diag);
    case BUILD_PLONKISH:
    case BUILD_AIR:
    case BUILD_RISCV:
      /* The CLI lowers the proof targets before it reaches this function. */
      break;
  }
  return diag_fail(m->diag, "USAGE", NULL, "unknown build target") + 2;
}

int lower_build(Machine *m, TargetPart part, FILE *out) {
  return lower_build_target(m, BUILD_EVM, part, out);
}
