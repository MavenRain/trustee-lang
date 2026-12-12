#include "rv_lower.h"
#include "front/check.h"

#include <string.h>

#define RV_ENTRIES 1024u
#define RV_NAME_BYTES 255u
#define RV_LOCALS 255u
#define RV_DEPTH 200u
#define RV_VISITS 524288u

enum { SC_NAT = 1u, SC_FLAG = 2u, SC_NONZERO = 4u, SC_ANY = 7u };

/* A fresh neutral is visible only while its continuation runs. For Fits
   evidence keep the original operands. For NonZero keep the tested value. */
typedef struct Binding Binding;
struct Binding {
  const Binding *outer;
  const Value *key;
  Op type;
  unsigned mask;
  const Value *guard;
  const IrExpr *value;
};

typedef struct {
  Machine *m;
  IrFunc *fn;
  unsigned visits; /* All entries share this budget. Count repeated subtrees. */
  const Binding *scope;
} Lower;

typedef struct {
  const IrStmt **items;
  size_t count, capacity;
} Block;

static void *reserve(Machine *m, size_t count, size_t size) {
  void *p;
  if (count > SIZE_MAX / size) {
    diag_fail(m->diag, "RISCV_LIMIT", m->def, "allocation size overflow");
    return NULL;
  }
  p = arena_alloc(m->arena, count * size);
  if (!p)
    diag_fail(m->diag, "OOM", m->def, "out of memory");
  return p;
}

/* Each IF needs a fresh local. A block ends with one SET or RETURN. */
static IrStmt *emit(Lower *l, Block *b, IrStmtKind kind, const IrExpr *expr) {
  IrStmt *s;
  if (b->count >= RV_LOCALS + 1u) {
    diag_fail(l->m->diag, "RISCV_LIMIT", l->m->def, "too many statements in a block");
    return NULL;
  }
  if (b->count == b->capacity) {
    size_t cap = b->capacity ? 2 * b->capacity : 1;
    const IrStmt **items = reserve(l->m, cap, sizeof *items);
    if (!items)
      return NULL;
    if (b->count)
      memcpy(items, b->items, b->count * sizeof *items);
    b->capacity = cap;
    b->items = items;
  }
  s = reserve(l->m, 1, sizeof *s);
  if (!s)
    return NULL;
  s->kind = kind;
  s->expr = expr;
  b->items[b->count++] = s;
  return s;
}

static int visit(Lower *l, unsigned depth) {
  if (depth > RV_DEPTH)
    return diag_fail(l->m->diag, "RISCV_DEPTH", l->m->def,
                     "more than %u active scalar nodes", RV_DEPTH);
  if (++l->visits > RV_VISITS)
    return diag_fail(l->m->diag, "RISCV_LIMIT", l->m->def, "too many scalar nodes");
  return 1;
}

static int fresh(Lower *l, IrExpr *e) {
  if (l->fn->local_count >= RV_LOCALS)
    return diag_fail(l->m->diag, "RISCV_LIMIT", l->m->def, "too many scalar locals");
  e->kind = IR_EXPR_LOCAL;
  e->local = l->fn->local_count++;
  return 1;
}

static uint32_t next_level(const Lower *l) {
  return l->scope ? (uint32_t)l->scope->key->nat + 1 : l->fn->param_count;
}

static const Binding *binding(const Lower *l, const Value *key) {
  const Binding *p;
  for (p = l->scope; p; p = p->outer)
    if (p->key == key)
      return p;
  return NULL;
}

static int stuck(const Value *v, Op op, unsigned arity) {
  return v && v->kind == VAL_STUCK && v->op == op && v->args && v->argc == arity;
}

static int refuse(Lower *l) {
  return diag_fail(l->m->diag, "REFUSE_LOWER", l->m->def, "unsupported scalar expression");
}

static const IrExpr *scalar(Lower *l, Block *b, const Value *v, unsigned want,
                            unsigned *got, unsigned depth);

typedef struct {
  unsigned *got;
  uint32_t dest;
  const Value *arithmetic; /* A choice can select the proof of an operation. */
} Join;

static int assign(Lower *l, Block *b, const Value *v, Join join, unsigned depth) {
  const IrExpr *value;
  IrStmt *set;
  unsigned got = 0;
  if (join.arithmetic) {
    const Value *op = join.arithmetic;
    const Value *args[] = {op->args[0], op->args[1], v};
    v = val_op(l->m, VAL_STUCK, op->op, 0, 0, args, 3);
    if (!v)
      return refuse(l);
  }
  value = scalar(l, b, v, *join.got, &got, depth);
  if (!value)
    return 0;
  *join.got &= got;
  if (!*join.got)
    return refuse(l);
  set = emit(l, b, IR_STMT_SET, value);
  if (!set)
    return 0;
  set->local = join.dest;
  return 1;
}

/* A step takes a payload or the absence of one. Only the outer option
   writes a scalar. All the steps below it share that destination. */
typedef struct Step Step;
struct Step {
  const Value *expr;
  const Step *next;
  int payload; /* The inner option returns a payload instead of an Option. */
  Join join;
};

static int option(Lower *l, Block *b, const Value *v, const Step *k, unsigned depth);
static int pass(Lower *l, Block *b, const Value *value, const Step *k, unsigned depth);

static int scoped(Lower *l, Block *b, Binding *p, const Step *k, unsigned depth) {
  int ok;
  p->key = val_var(l->m, next_level(l));
  if (!p->key)
    return 0;
  p->outer = l->scope;
  l->scope = p;
  ok = pass(l, b, p->key, k, depth);
  l->scope = p->outer;
  return ok;
}

static int split(Lower *l, Block *b, const IrExpr *cond, Block yes, Block no);

/* A scalar payload needs a join. A Fits witness has no runtime word.
   Keep the walk bounded even on a shared input. */
static int witness_payload(Lower *l, const Value *v, unsigned depth, int *out) {
  while (stuck(v, OP_OPTION_ELIM, 3) || stuck(v, OP_FLAG_IF, 3)) {
    if (!visit(l, depth++))
      return 0;
    v = v->args[v->op == OP_FLAG_IF ? 1 : 0];
  }
  if (v && v->kind == VAL_VAR) {
    const Binding *p = binding(l, v);
    *out = p && (p->type == OP_ADD_FITS || p->type == OP_MUL_FITS);
    return 1;
  }
  *out = val_is(v, OP_FITS);
  return 1;
}

/* Check even a discarded payload. Bind a computed value to its IR in
   this arm, so a continuation can use it without repeating its branches. */
static int some(Lower *l, Block *b, const Value *v, const Step *k, unsigned depth) {
  Binding p = {0};
  int witness = 0;
  if (!v)
    return refuse(l);
  if (v->kind == VAL_NAT || val_is(v, OP_FLAG_YES) || val_is(v, OP_FLAG_NO)
      || val_is(v, OP_FITS)
      || (v->kind == VAL_VAR && (v->nat < l->fn->param_count || binding(l, v))))
    return pass(l, b, v, k, depth);
  if (!witness_payload(l, v, depth, &witness))
    return 0;
  if (!witness) {
    p.value = scalar(l, b, v, SC_ANY, &p.mask, depth);
    return p.value && scoped(l, b, &p, k, depth);
  }
  /* Pass each witness directly to its use inside the matching arm. */
  if (stuck(v, OP_FLAG_IF, 3)) {
    Block yes = {0}, no = {0};
    const IrExpr *cond;
    if (!visit(l, depth))
      return 0;
    cond = scalar(l, b, v->args[0], SC_FLAG, NULL, depth + 1);
    return cond && some(l, &yes, v->args[1], k, depth + 1)
      && some(l, &no, v->args[2], k, depth + 1) && split(l, b, cond, yes, no);
  }
  if (stuck(v, OP_OPTION_ELIM, 3)) {
    Step step = {.expr = v, .next = k, .payload = 1};
    return visit(l, depth) && option(l, b, v->args[2], &step, depth + 1);
  }
  return refuse(l);
}

static int pass(Lower *l, Block *b, const Value *value, const Step *k, unsigned depth) {
  const Value *v, *next;
  /* A missing payload skips map and bind. It still selects the fallback
     of the first option, which can itself produce another option. */
  while (!value && k->expr->op != OP_OPTION_ELIM)
    k = k->next;
  v = k->expr;
  /* A branch can run a pending map or bind more than once. */
  if (v->op != OP_OPTION_ELIM && !visit(l, depth))
    return 0;
  if (v->op == OP_MAP) {
    next = apply_value(l->m, v->args[0], value);
    return some(l, b, next, k->next, depth);
  }
  next = value ? apply_value(l->m, v->args[1], value) : v->args[0];
  if (!next || l->m->diag->set)
    return refuse(l);
  if (k->payload)
    return some(l, b, next, k->next, depth);
  if (k->next)
    return option(l, b, next, k->next, depth);
  return assign(l, b, next, k->join, depth);
}

static int split(Lower *l, Block *b, const IrExpr *cond, Block yes, Block no) {
  IrStmt *s = emit(l, b, IR_STMT_IF, cond);
  if (!s)
    return 0;
  s->body = (IrBlock){yes.items, yes.count};
  s->otherwise = (IrBlock){no.items, no.count};
  return 1;
}

static int option(Lower *l, Block *b, const Value *v, const Step *k, unsigned depth) {
  Block yes = {0}, no = {0};
  IrExpr *test;
  Binding p = {0};
  if (!visit(l, depth))
    return 0;
  if (val_is(v, OP_NONE) && !v->argc)
    return pass(l, b, NULL, k, depth + 1);
  if (val_is(v, OP_SOME) && v->argc == 1 && v->args)
    return some(l, b, v->args[0], k, depth + 1);
  if (stuck(v, OP_OPTION_ELIM, 3)
      || ((stuck(v, OP_MAP, 2) || stuck(v, OP_BIND, 2)) && v->inst == CARRIER_OPTION)) {
    Step step = {.expr = v, .next = k};
    unsigned arg = v->op == OP_MAP ? 1 : v->op == OP_BIND ? 0 : 2;
    return option(l, b, v->args[arg], &step, depth + 1);
  }
  if (stuck(v, OP_FLAG_IF, 3)) {
    const IrExpr *cond = scalar(l, b, v->args[0], SC_FLAG, NULL, depth + 1);
    return cond && option(l, &yes, v->args[1], k, depth + 1)
      && option(l, &no, v->args[2], k, depth + 1) && split(l, b, cond, yes, no);
  }
  if (!stuck(v, OP_NONZERO_OF, 1) && !stuck(v, OP_ADD_FITS_OF, 2)
      && !stuck(v, OP_MUL_FITS_OF, 2))
    return refuse(l);

  test = reserve(l->m, 1, sizeof *test);
  if (!test)
    return 0;
  test->kind = IR_EXPR_BINARY;
  test->left = scalar(l, b, v->args[0], SC_NAT, NULL, depth + 1);
  if (!test->left)
    return 0;
  p.guard = v;
  if (v->op == OP_NONZERO_OF) {
    IrExpr *zero = reserve(l->m, 1, sizeof *zero);
    if (!zero)
      return 0;
    zero->kind = IR_EXPR_CONST;
    zero->value = 0;
    test->op = IR_OP_EQ;
    test->right = zero;
    p.type = OP_NONZERO;
    p.mask = SC_NONZERO;
    p.value = test->left;
  } else {
    test->op = v->op == OP_ADD_FITS_OF ? IR_OP_ADD_CARRY : IR_OP_MUL_CARRY;
    test->right = scalar(l, b, v->args[1], SC_NAT, NULL, depth + 1);
    if (!test->right)
      return 0;
    p.type = v->op == OP_ADD_FITS_OF ? OP_ADD_FITS : OP_MUL_FITS;
  }
  /* A zero divisor and a carry both select none. Only the other arm
     gets a new witness. */
  if (!pass(l, &no, NULL, k, depth + 1) || !scoped(l, &yes, &p, k, depth + 1))
    return 0;
  return split(l, b, test, no, yes);
}

/* The checker ties a Fits proof to an operation and both operands. Keep
   that link across continuation applications, including rebuilt terms. */
static int fits(Lower *l, const Value *v, unsigned depth) {
  const Value *x = v->args[0], *y = v->args[1], *w = v->args[2];
  const Binding *p = binding(l, w);
  int add = v->op == OP_NAT_ADD;
  if (!visit(l, depth) || !x || !y || !w)
    return 0;
  if (p && p->guard && p->type == (add ? OP_ADD_FITS : OP_MUL_FITS))
    return conv_values(l->m, next_level(l), x, p->guard->args[0])
      && conv_values(l->m, next_level(l), y, p->guard->args[1]);
  if (!val_is(w, OP_FITS) || w->argc || x->kind != VAL_NAT || y->kind != VAL_NAT)
    return 0;
  return add ? x->nat <= UINT64_MAX - y->nat : !x->nat || y->nat <= UINT64_MAX / x->nat;
}

static int choice(const Value *v) {
  return stuck(v, OP_FLAG_IF, 3) || stuck(v, OP_OPTION_ELIM, 3);
}

/* Check the operation and operand types before erasing them. In particular,
   a Flag result alone does not imply that a comparison uses Nat operands. */
static const IrExpr *scalar(Lower *l, Block *b, const Value *v, unsigned want,
                            unsigned *got, unsigned depth) {
  Machine *m = l->m;
  IrExpr *e;
  if (!visit(l, depth))
    return NULL;
  if (v && v->kind == VAL_VAR && v->nat >= l->fn->param_count) {
    const Binding *p = binding(l, v);
    if (p && p->value && (p->mask & want)) {
      if (got)
        *got = p->mask & want;
      return p->value;
    }
    refuse(l);
    return NULL;
  }
  if ((want & SC_NAT) && stuck(v, OP_NONZERO_VALUE, 1)) {
    const IrExpr *inner = scalar(l, b, v->args[0], SC_NONZERO, NULL, depth + 1);
    if (inner && got)
      *got = SC_NAT;
    return inner;
  }

  e = reserve(m, 1, sizeof *e);
  if (!e)
    return NULL;
  if (v && v->kind == VAL_NAT && (want & (SC_NAT | (v->nat ? SC_NONZERO : 0u)))) {
    e->kind = IR_EXPR_CONST;
    e->value = v->nat;
    if (got)
      *got = want & (SC_NAT | (v->nat ? SC_NONZERO : 0u));
  } else if ((want & SC_FLAG) && (val_is(v, OP_FLAG_YES) || val_is(v, OP_FLAG_NO))) {
    e->kind = IR_EXPR_CONST;
    e->value = val_is(v, OP_FLAG_YES);
    if (got)
      *got = SC_FLAG;
  } else if (v && v->kind == VAL_VAR && v->nat < l->fn->param_count
             && (want & (l->fn->params[v->nat] == IR_SCALAR_NAT ? SC_NAT : SC_FLAG))) {
    e->kind = IR_EXPR_LOCAL;
    e->local = (uint32_t)v->nat;
    if (got)
      *got = l->fn->params[v->nat] == IR_SCALAR_NAT ? SC_NAT : SC_FLAG;
  } else if (choice(v) || ((want & SC_NAT) && (stuck(v, OP_NAT_ADD, 3)
             || stuck(v, OP_NAT_MUL, 3)) && choice(v->args[2]))) {
    unsigned mask = choice(v) ? want : SC_NAT;
    Join join = {.got = &mask};
    /* Keep the operation under the guard that supplies its proof. */
    if (!choice(v)) {
      join.arithmetic = v;
      v = v->args[2];
      if (!visit(l, ++depth))
        return NULL;
    }
    if (v->op == OP_FLAG_IF) {
      Block yes = {0}, no = {0};
      const IrExpr *cond = scalar(l, b, v->args[0], SC_FLAG, NULL, depth + 1);
      if (!cond || !fresh(l, e))
        return NULL;
      join.dest = e->local;
      if (!assign(l, &yes, v->args[1], join, depth + 1)
          || !assign(l, &no, v->args[2], join, depth + 1)
          || !split(l, b, cond, yes, no))
        return NULL;
    } else {
      Step k = {.expr = v, .join = join};
      if (!fresh(l, e))
        return NULL;
      k.join.dest = e->local;
      if (!option(l, b, v->args[2], &k, depth + 1))
        return NULL;
    }
    if (got)
      *got = mask;
  } else {
    unsigned right = SC_NAT, out = SC_NAT;
    e->kind = IR_EXPR_BINARY;
    if ((want & SC_NAT) && stuck(v, OP_NAT_SUB, 2))
      e->op = IR_OP_SUB;
    else if ((want & SC_FLAG) && (stuck(v, OP_NAT_EQ, 2) || stuck(v, OP_NAT_LE, 2))) {
      e->op = v->op == OP_NAT_EQ ? IR_OP_EQ : IR_OP_LE;
      out = SC_FLAG;
    } else if ((want & SC_NAT) && (stuck(v, OP_NAT_ADD, 3) || stuck(v, OP_NAT_MUL, 3))
               && fits(l, v, depth + 1))
      e->op = v->op == OP_NAT_ADD ? IR_OP_ADD : IR_OP_MUL;
    else if ((want & SC_NAT) && (stuck(v, OP_NAT_DIV, 2) || stuck(v, OP_NAT_MOD, 2))) {
      e->op = v->op == OP_NAT_DIV ? IR_OP_DIV : IR_OP_MOD;
      right = SC_NONZERO;
    } else {
      refuse(l);
      return NULL;
    }
    e->left = scalar(l, b, v->args[0], SC_NAT, NULL, depth + 1);
    if (!e->left)
      return NULL;
    e->right = scalar(l, b, v->args[1], right, NULL, depth + 1);
    if (!e->right)
      return NULL;
    if (got)
      *got = out;
  }
  return e;
}

static int scalar_signature(const Entry *e) {
  uint32_t i;
  if (e->result_option || e->result_time)
    return 0;
  for (i = 0; i < e->param_count; i++)
    if (e->param_time[i])
      return 0;
  return 1;
}

static int lower_entry(Lower *l, uint32_t index, const Entry *e) {
  Machine *m = l->m;
  IrFunc *fn = l->fn;
  IrScalar *params = NULL;
  const Value *v;
  const IrExpr *ret;
  Block body = {0};
  uint32_t i;
  if (!m->def[0] || strlen(m->def) > RV_NAME_BYTES || e->param_count > 32u)
    return diag_fail(m->diag, "RISCV_LIMIT", m->def, "entry name or arity exceeds the limit");
  if (e->param_count) {
    params = reserve(m, e->param_count, sizeof *params);
    if (!params)
      return 0;
  }
  fn->name = m->def;
  fn->params = params;
  fn->param_count = e->param_count;
  fn->local_count = e->param_count;
  fn->result = e->result_flag ? IR_SCALAR_FLAG : IR_SCALAR_NAT;
  m->fuel = EVAL_FUEL_STEPS;
  v = def_value(m, index);
  for (i = 0; v && i < e->param_count; i++) {
    const Value *arg = val_var(m, i);
    params[i] = e->param_flag[i] ? IR_SCALAR_FLAG : IR_SCALAR_NAT;
    v = arg ? apply_value(m, v, arg) : NULL;
  }
  if (!v || m->diag->set)
    return diag_fail(m->diag, "REFUSE_LOWER", m->def, "cannot evaluate the scalar body");
  ret = scalar(l, &body, v, e->result_flag ? SC_FLAG : SC_NAT, NULL, 1);
  if (!ret || !emit(l, &body, IR_STMT_RETURN, ret))
    return 0;
  fn->body.items = body.items;
  fn->body.count = body.count;
  return 1;
}

int rv_lower_program(Machine *m, IrProgram *out) {
  Machine work = *m;
  Lower l = {.m = &work};
  IrFunc *funcs = NULL;
  size_t count = 0;
  uint32_t i;
  out->funcs = NULL;
  out->func_count = 0;
  if (m->diag->set)
    return 1;

  /* Evaluation can fill the definition caches. Keep them and all temporary
     modes private. The checked terms, arena and diagnostic sink are shared. */
  work.def = NULL;
  work.unfold_on = 0;
  work.lower_time = 0;
  work.accel_off = 0;
  if (work.def_count) {
    size_t cap = work.def_count < RV_ENTRIES ? work.def_count : RV_ENTRIES;
    work.defs = reserve(&work, work.def_count, sizeof *work.defs);
    if (!work.defs)
      return 1;
    memcpy(work.defs, m->defs, work.def_count * sizeof *work.defs);
    funcs = reserve(&work, cap, sizeof *funcs);
    if (!funcs)
      return 1;
  }
  for (i = 0; i < work.def_count; i++) {
    Entry e;
    int entry;
    if (work.defs[i].origin != ORIGIN_PROGRAM)
      continue;
    work.def = work.defs[i].name;
    work.fuel = EVAL_FUEL_STEPS;
    entry = entry_of(&work, work.defs[i].type, &e);
    if (work.diag->set)
      return 1;
    if (!entry || !scalar_signature(&e))
      continue;
    if (count == RV_ENTRIES) {
      diag_fail(work.diag, "RISCV_LIMIT", work.def, "too many scalar entries");
      return 1;
    }
    l.fn = &funcs[count];
    if (!lower_entry(&l, i, &e))
      return 1;
    count++;
  }
  if (count == 0) {
    diag_fail(work.diag, "REFUSE_LOWER", NULL, "no scalar entry");
    return 1;
  }
  out->funcs = funcs;
  out->func_count = count;
  return 0;
}
