/* Check scalar lowering, instruction fields and guest images. */
#include "base/sha256.h"
#include "front/check.h"
#include "front/front.h"
#include "rv_lower.h"
#include "riscv.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

/* Use the private assembler in this translation unit only. */
#include "riscv.c"

static int signature(const IrFunc *f, const char *name, const char *args,
                     IrScalar result, unsigned temps) {
  size_t i;
  if (!f->name || strcmp(f->name, name) || f->result != result
      || f->param_count != strlen(args) || f->local_count != strlen(args) + temps)
    return 0;
  for (i = 0; i < f->param_count; i++)
    if (!f->params || f->params[i] != (args[i] == 'F' ? IR_SCALAR_FLAG : IR_SCALAR_NAT))
      return 0;
  return 1;
}

static const IrExpr *returned(const IrFunc *f) {
  const IrBlock b = f->body;
  return b.count == 1 && b.items && b.items[0] && b.items[0]->kind == IR_STMT_RETURN
    ? b.items[0]->expr : NULL;
}

static int local(const IrExpr *e, unsigned n) {
  return e && e->kind == IR_EXPR_LOCAL && e->local == n;
}

static int literal(const IrExpr *e, uint64_t n) {
  return e && e->kind == IR_EXPR_CONST && e->value == n;
}

static int binary(const IrExpr *e, IrOp op) {
  return e && e->kind == IR_EXPR_BINARY && e->op == op;
}

static int set_from(IrBlock b, unsigned dest, unsigned src) {
  return b.count == 1 && b.items && b.items[0] && b.items[0]->kind == IR_STMT_SET
    && b.items[0]->local == dest && local(b.items[0]->expr, src);
}

static int entries(const IrFunc *f) {
  const IrExpr *sub = returned(f), *le = returned(f + 1);
  const IrBlock b = f[2].body;
  const IrStmt *test;
  if (b.count != 2 || !b.items || !b.items[0] || !b.items[1])
    return 0;
  test = b.items[0];
  return signature(f, "discount", "NN", IR_SCALAR_NAT, 0)
    && binary(sub, IR_OP_SUB) && local(sub->left, 0) && local(sub->right, 1)
    && signature(f + 1, "cheap", "N", IR_SCALAR_FLAG, 0)
    && binary(le, IR_OP_LE) && local(le->left, 0) && literal(le->right, 100)
    && signature(f + 2, "pick", "FNN", IR_SCALAR_NAT, 1)
    && test->kind == IR_STMT_IF && local(test->expr, 0)
    && set_from(test->body, 3, 1) && set_from(test->otherwise, 3, 2)
    && b.items[1]->kind == IR_STMT_RETURN && local(b.items[1]->expr, 3);
}

static int equality(const IrFunc *f) {
  const IrExpr *eq = returned(f);
  return signature(f, "same", "NN", IR_SCALAR_FLAG, 0)
    && binary(eq, IR_OP_EQ) && local(eq->left, 0) && local(eq->right, 1);
}

static int constants(const IrFunc *f) {
  return signature(f, "top", "", IR_SCALAR_NAT, 0) && literal(returned(f), UINT64_MAX)
    && signature(f + 1, "yes", "", IR_SCALAR_FLAG, 0) && literal(returned(f + 1), 1)
    && signature(f + 2, "no", "", IR_SCALAR_FLAG, 0) && literal(returned(f + 2), 0)
    && signature(f + 3, "floorSub", "", IR_SCALAR_NAT, 0) && literal(returned(f + 3), 0);
}

#define NAMES "a0 a1 a2 a3 a4 a5 a6 a7 a8 a9 a10 a11 a12 a13 a14 a15 " \
              "a16 a17 a18 a19 a20 a21 a22 a23 a24 a25 a26 a27 a28 a29 a30 a31"
static const char arities[] =
  "def edges : (" NAMES " : Nat) -> Nat := fun (" NAMES " : Nat) => natSub a0 a31\n"
  "def extra : (" NAMES " x : Nat) -> Nat := fun (" NAMES " x : Nat) => x\n";

static int boundary(const IrFunc *f) {
  const IrExpr *e = returned(f);
  return signature(f, "edges", "NNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNN", IR_SCALAR_NAT, 0)
    && binary(e, IR_OP_SUB) && local(e->left, 0) && local(e->right, 31);
}

static int nine(const IrFunc *f) {
  return signature(f, "nine", "", IR_SCALAR_NAT, 0) && literal(returned(f), 9);
}

static int helper(const IrFunc *f) {
  const IrExpr *e = returned(f);
  return signature(f, "via", "N", IR_SCALAR_NAT, 0)
    && binary(e, IR_OP_SUB) && local(e->left, 0) && literal(e->right, 7);
}

static int nested(const IrFunc *f) {
  const IrBlock b = f->body;
  const IrStmt *s, *ret;
  if (b.count != 2 || !b.items || !b.items[0] || !b.items[1])
    return 0;
  s = b.items[0];
  ret = b.items[1];
  return signature(f, "choose", "NNFF", IR_SCALAR_FLAG, 1)
    && s->kind == IR_STMT_IF && binary(s->expr, IR_OP_LE)
    && binary(s->expr->left, IR_OP_SUB) && local(s->expr->left->left, 1)
    && literal(s->expr->left->right, 4) && local(s->expr->right, 0)
    && set_from(s->body, 4, 2) && set_from(s->otherwise, 4, 3)
    && ret->kind == IR_STMT_RETURN && local(ret->expr, 4);
}

/* The inner IF belongs to the true arm. The next IF belongs to the
   enclosing block. Both joined values must survive to the subtraction. */
static int joins(const IrFunc *f) {
  const IrBlock b = f->body;
  const IrStmt *outer, *inner, *other, *ret;
  if (!signature(f, "joins", "FFNNN", IR_SCALAR_NAT, 3)
      || b.count != 3 || !b.items || !b.items[0] || !b.items[1] || !b.items[2])
    return 0;
  outer = b.items[0];
  other = b.items[1];
  ret = b.items[2];
  if (outer->kind != IR_STMT_IF || !local(outer->expr, 0) || outer->body.count != 2
      || !outer->body.items || !outer->body.items[0] || !outer->body.items[1])
    return 0;
  inner = outer->body.items[0];
  return inner->kind == IR_STMT_IF && local(inner->expr, 1)
    && set_from(inner->body, 6, 2) && set_from(inner->otherwise, 6, 3)
    && outer->body.items[1]->kind == IR_STMT_SET && outer->body.items[1]->local == 5
    && local(outer->body.items[1]->expr, 6) && set_from(outer->otherwise, 5, 4)
    && other->kind == IR_STMT_IF && local(other->expr, 1)
    && set_from(other->body, 7, 3) && set_from(other->otherwise, 7, 4)
    && ret->kind == IR_STMT_RETURN && binary(ret->expr, IR_OP_SUB)
    && local(ret->expr->left, 5) && local(ret->expr->right, 7);
}

/* A scalar option joins all its paths at one local. Look through only
   the expected statements. A computation outside its guard must fail. */
static const IrStmt *choice(const IrFunc *f, unsigned dest) {
  const IrBlock b = f->body;
  if (b.count != 2 || !b.items || !b.items[0] || !b.items[1]
      || b.items[0]->kind != IR_STMT_IF || b.items[1]->kind != IR_STMT_RETURN
      || !local(b.items[1]->expr, dest))
    return NULL;
  return b.items[0];
}

static const IrStmt *branch(IrBlock b) {
  return b.count == 1 && b.items && b.items[0] && b.items[0]->kind == IR_STMT_IF
    ? b.items[0] : NULL;
}

static const IrExpr *assigned(IrBlock b, unsigned dest) {
  return b.count == 1 && b.items && b.items[0] && b.items[0]->kind == IR_STMT_SET
    && b.items[0]->local == dest ? b.items[0]->expr : NULL;
}

static int pair_op(const IrExpr *e, IrOp op) {
  return binary(e, op) && local(e->left, 0) && local(e->right, 1);
}

static int checked_pair(const IrFunc *f, const char *name, IrOp carry, IrOp op, int seen) {
  const IrStmt *s = choice(f, 2);
  return signature(f, name, "NN", IR_SCALAR_NAT, 1) && s && pair_op(s->expr, carry)
    && literal(assigned(s->body, 2), seen ? 0 : 7)
    && (seen ? literal(assigned(s->otherwise, 2), 1)
             : pair_op(assigned(s->otherwise, 2), op));
}

static int fits_grid(const IrFunc *f) {
  return signature(f, "addEdge", "", IR_SCALAR_NAT, 0) && literal(returned(f), UINT64_MAX)
    && signature(f + 1, "mulEdge", "", IR_SCALAR_NAT, 0) && literal(returned(f + 1), UINT64_MAX)
    && signature(f + 2, "mulZero", "", IR_SCALAR_NAT, 0) && literal(returned(f + 2), 0)
    && checked_pair(f + 3, "addOr", IR_OP_ADD_CARRY, IR_OP_ADD, 0)
    && checked_pair(f + 4, "mulOr", IR_OP_MUL_CARRY, IR_OP_MUL, 0)
    && checked_pair(f + 5, "addSeen", IR_OP_ADD_CARRY, IR_OP_ADD, 1)
    && checked_pair(f + 6, "mulSeen", IR_OP_MUL_CARRY, IR_OP_MUL, 1)
    && checked_pair(f + 7, "addBind", IR_OP_ADD_CARRY, IR_OP_ADD, 0)
    && checked_pair(f + 8, "mulBind", IR_OP_MUL_CARRY, IR_OP_MUL, 0);
}

static int zero_test(const IrStmt *s) {
  return s && binary(s->expr, IR_OP_EQ) && literal(s->expr->right, 0);
}

static int guarded(const IrFunc *f, const char *name, IrOp op) {
  const IrStmt *s = choice(f, 2);
  return signature(f, name, "NN", IR_SCALAR_NAT, 1)
    && zero_test(s) && local(s->expr->left, 1) && literal(assigned(s->body, 2), 7)
    && pair_op(assigned(s->otherwise, 2), op);
}

static int scalar_grid(const IrFunc *f) {
  const IrExpr *eq = returned(f + 2);
  const IrStmt *s = choice(f + 3, 32);
  return guarded(f, "divOr", IR_OP_DIV) && guarded(f + 1, "remOr", IR_OP_MOD)
    && signature(f + 2, "sameNine", "N", IR_SCALAR_FLAG, 0)
    && binary(eq, IR_OP_EQ) && local(eq->left, 0) && literal(eq->right, 9)
    && signature(f + 3, "pick32", "FNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNN", IR_SCALAR_NAT, 1)
    && s && local(s->expr, 0) && set_from(s->body, 32, 1) && set_from(s->otherwise, 32, 31);
}

static int nested_options(const IrFunc *f) {
  const IrStmt *direct = choice(f, 2), *map = choice(f + 1, 3), *replace = choice(f + 2, 3);
  const IrStmt *inner, *use;
  const IrExpr *eq;
  if (!direct || !map || !replace || !(inner = branch(map->body))
      || !(use = branch(replace->body)))
    return 0;
  eq = assigned(inner->otherwise, 3);
  return signature(f, "chooseSome", "FN", IR_SCALAR_NAT, 1)
    && local(direct->expr, 0) && set_from(direct->body, 2, 1)
    && literal(assigned(direct->otherwise, 2), 17)
    && signature(f + 1, "nestedMap", "FFN", IR_SCALAR_FLAG, 1)
    && local(map->expr, 0) && literal(assigned(map->otherwise, 3), 0)
    && local(inner->expr, 1) && literal(assigned(inner->body, 3), 0)
    && binary(eq, IR_OP_EQ) && literal(eq->right, 9) && binary(eq->left, IR_OP_SUB)
    && local(eq->left->left, 2) && literal(eq->left->right, 1)
    && signature(f + 2, "replaceMissing", "FFN", IR_SCALAR_NAT, 1)
    && local(replace->expr, 0) && literal(assigned(replace->otherwise, 3), 5)
    && local(use->expr, 1) && set_from(use->body, 3, 2)
    && literal(assigned(use->otherwise, 3), 13);
}

static int scoped_fits(const IrFunc *f) {
  const IrStmt *sum = choice(f, 2), *product = sum ? branch(sum->otherwise) : NULL;
  const IrExpr *mul = product ? assigned(product->otherwise, 2) : NULL;
  return signature(f, "twiceSum", "NN", IR_SCALAR_NAT, 1)
    && sum && pair_op(sum->expr, IR_OP_ADD_CARRY) && literal(assigned(sum->body, 2), 23)
    && product && binary(product->expr, IR_OP_MUL_CARRY)
    && pair_op(product->expr->left, IR_OP_ADD) && literal(product->expr->right, 2)
    && literal(assigned(product->body, 2), 23) && binary(mul, IR_OP_MUL)
    && pair_op(mul->left, IR_OP_ADD) && literal(mul->right, 2);
}

static int scoped_nonzero(const IrFunc *f) {
  const IrStmt *d = choice(f, 2), *r = d ? branch(d->otherwise) : NULL;
  const IrExpr *quot = r ? assigned(r->otherwise, 2) : NULL;
  return signature(f, "twoDivisors", "NN", IR_SCALAR_NAT, 1)
    && zero_test(d) && local(d->expr->left, 1) && literal(assigned(d->body, 2), 19)
    && zero_test(r) && pair_op(r->expr->left, IR_OP_MOD) && literal(assigned(r->body, 2), 19)
    && binary(quot, IR_OP_DIV) && local(quot->left, 1) && pair_op(quot->right, IR_OP_MOD);
}

static int options(const IrFunc *f) {
  return nested_options(f) && scoped_fits(f + 3) && scoped_nonzero(f + 4);
}

typedef struct {
  const char *label, *file, *text;
  CheckMode mode;
  size_t count;
  int (*inspect)(const IrFunc *);
  const char *code, *def;
  const char *domain;
  void (*prepare)(Machine *);
  unsigned definitions;
} Case;

static void previous(Machine *m) {
  diag_fail(m->diag, "PRIOR", "earlier", "keep this diagnostic");
}

static void no_space(Machine *m) {
  m->arena->limit_bytes = m->arena->used_bytes;
  /* Use the rest of the current chunk too. */
  while (arena_alloc(m->arena, 16) != NULL) {}
}

static void at_depth_limit(Machine *m) {
  m->depth = EVAL_DEPTH_LIMIT;
}

/* Inject invalid evidence only after the front end accepts the input. */
static void bad_divisor(Machine *m) {
  const Value *args[2];
  args[0] = val_nat(m, 9);
  args[1] = val_nat(m, 0);
  m->defs[m->def_count - 1].value = val_op(m, VAL_STUCK, OP_NAT_DIV, 0, 0, args, 2);
}

static void bad_fits(Machine *m) {
  const Value *args[3];
  args[0] = val_nat(m, UINT64_MAX);
  args[1] = val_nat(m, 1);
  args[2] = val_make(m, OP_FITS, 0, 0, NULL, NULL, NULL);
  m->defs[m->def_count - 1].value = val_op(m, VAL_STUCK, OP_NAT_ADD, 0, 0, args, 3);
}

static void bad_nonzero_choice(Machine *m) {
  m->defs[m->def_count - 2].value = val_nat(m, 0);
}

static int deep(const IrFunc *f) {
  const IrExpr *e = returned(f);
  unsigned i;
  for (i = 0; i < 199; i++) {
    if (!binary(e, IR_OP_SUB) || !literal(e->right, 1))
      return 0;
    e = e->left;
  }
  return signature(f, "deep", "N", IR_SCALAR_NAT, 0) && local(e, 0);
}

static int full_table(const IrFunc *f) {
  unsigned i;
  for (i = 0; i < 1024; i++) {
    char name[32];
    snprintf(name, sizeof name, "item%u", i);
    if (!signature(f + i, name, "", IR_SCALAR_NAT, 0) || !literal(returned(f + i), i))
      return 0;
  }
  return 1;
}

static int visit_limit(const IrFunc *f) {
  const IrExpr *e = returned(f);
  unsigned i;
  for (i = 0; i < 18; i++) {
    if (!binary(e, IR_OP_SUB) || !e->right)
      return 0;
    e = e->left;
  }
  return signature(f, "tree", "N", IR_SCALAR_NAT, 0) && local(e, 0) && nine(f + 1);
}

static int carry_branches(const IrFunc *f) {
  return checked_pair(f, "carry", IR_OP_ADD_CARRY, IR_OP_ADD, 1);
}

static int multiply_carry(const IrFunc *f) {
  return checked_pair(f, "times", IR_OP_MUL_CARRY, IR_OP_MUL, 0);
}

static int guarded_division(const IrFunc *f) {
  return guarded(f, "divide", IR_OP_DIV);
}

static int known_divisors(const IrFunc *f) {
  const IrExpr *div = returned(f + 1);
  return signature(f, "zeroCase", "N", IR_SCALAR_NAT, 0) && literal(returned(f), 11)
    && signature(f + 1, "half", "N", IR_SCALAR_NAT, 0)
    && binary(div, IR_OP_DIV) && local(div->left, 0) && literal(div->right, 2);
}

/* The inner decision selects evidence. Neither arithmetic operation
   may appear on an overflow path. */
static int proof_choice(const IrFunc *f, const char *name, IrOp carry, IrOp op) {
  const IrStmt *s = choice(f, 3);
  const IrStmt *p;
  if (!signature(f, name, "NNF", IR_SCALAR_NAT, 2) || !s || !pair_op(s->expr, carry)
      || !literal(assigned(s->body, 3), 7) || s->otherwise.count != 2
      || !s->otherwise.items || !s->otherwise.items[0] || !s->otherwise.items[1])
    return 0;
  p = s->otherwise.items[0];
  return p->kind == IR_STMT_IF && local(p->expr, 2)
    && pair_op(assigned(p->body, 4), op) && pair_op(assigned(p->otherwise, 4), op)
    && s->otherwise.items[1]->kind == IR_STMT_SET && s->otherwise.items[1]->local == 3
    && local(s->otherwise.items[1]->expr, 4);
}

static int select_proof(const IrFunc *f) {
  return proof_choice(f, "chooseAdd", IR_OP_ADD_CARRY, IR_OP_ADD)
    && proof_choice(f + 1, "chooseMul", IR_OP_MUL_CARRY, IR_OP_MUL);
}

static int mapped_choice(const IrFunc *f, const char *name) {
  const IrStmt *s = choice(f, 3), *p = s ? branch(s->otherwise) : NULL;
  return signature(f, name, "NNF", IR_SCALAR_NAT, 1)
    && s && pair_op(s->expr, IR_OP_ADD_CARRY) && literal(assigned(s->body, 3), 7)
    && p && local(p->expr, 2) && pair_op(assigned(p->body, 3), IR_OP_ADD)
    && pair_op(assigned(p->otherwise, 3), IR_OP_ADD);
}

static int map_proof(const IrFunc *f) {
  return mapped_choice(f, "mapProof") && mapped_choice(f + 1, "mapFallback");
}

static int nonzero_branch(const IrFunc *f, const char *name, const char *args,
                          unsigned test_local, int flag_cond, unsigned sub_right) {
  const IrStmt *s = choice(f, 2), *inner, *use;
  const IrExpr *div;
  if (!signature(f, name, args, IR_SCALAR_NAT, 2) || !zero_test(s)
      || !local(s->expr->left, test_local) || !literal(assigned(s->body, 2), 7)
      || s->otherwise.count != 2 || !s->otherwise.items
      || !s->otherwise.items[0] || !s->otherwise.items[1])
    return 0;
  inner = s->otherwise.items[0];
  use = s->otherwise.items[1];
  if (inner->kind != IR_STMT_IF || use->kind != IR_STMT_SET || use->local != 2)
    return 0;
  if (flag_cond) {
    if (!local(inner->expr, 0) || !literal(assigned(inner->body, 3), 1))
      return 0;
    if (sub_right ? !literal(assigned(inner->otherwise, 3), 2)
                  : !set_from(inner->otherwise, 3, 1))
      return 0;
  } else {
    if (!zero_test(inner) || !local(inner->expr->left, 1)
        || !literal(assigned(inner->body, 3), 1)
        || !set_from(inner->otherwise, 3, 1))
      return 0;
  }
  div = sub_right ? (binary(use->expr, IR_OP_SUB) && local(use->expr->right, 3)
                     ? use->expr->left : NULL)
                  : use->expr;
  return binary(div, IR_OP_DIV) && literal(div->left, 100) && local(div->right, 3);
}

static int nonzero_choice(const IrFunc *f) {
  return nonzero_branch(f, "nzPick", "FN", 1, 1, 0)
    && nonzero_branch(f + 1, "nzConst", "FN", 1, 1, 1)
    && nonzero_branch(f + 2, "nzOpt", "NN", 0, 0, 0);
}

static int option_edge(const IrFunc *f) {
  const IrStmt *s = choice(f, 2);
  return signature(f, "edge", "FN", IR_SCALAR_NAT, 1) && s && local(s->expr, 0)
    && set_from(s->body, 2, 1) && literal(assigned(s->otherwise, 2), 0);
}

static int option_work(const IrFunc *f) {
  static const unsigned levels[] = {17, 16, 15, 14, 13, 12, 12};
  unsigned i, j;
  for (i = 0; i < sizeof levels / sizeof levels[0]; i++) {
    const IrExpr *e = returned(f + i);
    char name[16];
    snprintf(name, sizeof name, "tree%u", i);
    if (!signature(f + i, name, "N", IR_SCALAR_NAT, 0))
      return 0;
    for (j = 0; j < levels[i]; j++) {
      if (!binary(e, IR_OP_SUB) || !e->right)
        return 0;
      e = e->left;
    }
    if (!local(e, 0))
      return 0;
  }
  return option_edge(f + i);
}

/* The root, condition, two constructors and both payload paths take
   seven visits. The longest path has four active nodes before map. */
#define EDGE "def edge : Flag -> Nat -> Nat := fun (f : Flag) (n : Nat) => " \
             "option 0 (fun (x : Nat) => x) "
#define SOURCE "(flagIf f (some n) none)"
#define MAPS(n) EDGE "(fold (fun (r : Option Nat) => map (fun (x : Nat) => x) r) " SOURCE " " #n ")\n"
/* The seven trees have 262144 leaves and 524281 nodes in total. */
#define SUBTREE(i, n) "def tree" #i " : Nat -> Nat := fun (x : Nat) => " \
                      "fold (fun (r : Nat) => natSub r r) x " #n "\n"
#define FOREST SUBTREE(0, 17) SUBTREE(1, 16) SUBTREE(2, 15) SUBTREE(3, 14) \
               SUBTREE(4, 13) SUBTREE(5, 12) SUBTREE(6, 12)

#define NINE "def nine : Nat := 9\n"
/* A full binary tree with 2^18 leaves needs 524287 visits. */
#define TREE "def tree : Nat -> Nat := fun (n : Nat) => fold (fun (r : Nat) => natSub r r) n 18\n"
#define NO_ENTRY .code = "REFUSE_LOWER", .def = "-"
static const Case cases[] = {
  {.label = "entries", .file = "examples/entries.lang", .text = "",
   .count = 3, .inspect = entries},
  {.label = "second-local", .text =
    "def same : Nat -> Nat -> Flag := fun (x y : Nat) => natEq x y\n",
   .count = 1, .inspect = equality},
  {.label = "constants", .text =
    "def top : Nat := 18446744073709551615\n"
    "def yes : Flag := flagYes\n"
    "def no : Flag := flagNo\n"
    "def floorSub : Nat := natSub 3 5\n", .count = 4, .inspect = constants},
  {.label = "arity-32-33", .text = arities, .count = 1, .inspect = boundary},
  {.label = "helper", .text =
    "def reducePair : Prod Nat Nat -> Nat := fun (p : Prod Nat Nat) => natSub (first p) (second p)\n"
    "def via : Nat -> Nat := fun (n : Nat) => reducePair (pair n 7)\n",
   .count = 1, .inspect = helper},
  {.label = "flag-result", .text =
    "def choose : Nat -> Nat -> Flag -> Flag -> Flag := "
    "fun (x y : Nat) (f g : Flag) => flagIf (natLe (natSub y 4) x) f g\n",
   .count = 1, .inspect = nested},
  {.label = "nested-joins", .text =
    "def joins : Flag -> Flag -> Nat -> Nat -> Nat -> Nat := "
    "fun (f g : Flag) (x y z : Nat) => natSub (flagIf f (flagIf g x y) z) (flagIf g y z)\n",
   .count = 1, .inspect = joins},
  {.label = "program-origin", .domain = "def domainNine : Nat := 9\n",
   .text = NINE, .count = 1, .inspect = nine},
  {.label = "option-result", .text =
    "def maybe : Option Nat := some 4\n" NINE, .count = 1, .inspect = nine},
  {.label = "time-parameter", .text =
    "def past : Nat -> Time -> Flag := fun (n : Nat) (t : Time) => flagNo\n" NINE,
   .count = 1, .inspect = nine},
  {.label = "time-result", .text =
    "def tickBase : Time := tzero\n" NINE, .count = 1, .inspect = nine},
  {.label = "other-types", .text =
    "def word : U256 := 0x7u\n"
    "def field : F BN254 := 3\n"
    "def narrow : U32 -> Nat := fun (x : U32) => 0\n"
    "def full : U64 -> Nat := fun (x : U64) => 0\n"
    "def boolean : Bool -> Nat := fun (x : Bool) => 0\n" NINE,
   .count = 1, .inspect = nine},
  {.label = "empty", .text = "", NO_ENTRY},
  {.label = "proof-only", .file = "examples/circuit-bn254.lang", .text = "", NO_ENTRY},
  {.label = "contract-only", .text =
    "state State := makeState (count : Nat)\n"
    "def init : State := makeState 0\n"
    "def keep : Env -> State -> Option (Prod State (List Out)) := fun e s => some (pair s nil)\n",
   NO_ENTRY},
  {.label = "coexist", .file = "test/circuit-coexist.lang", .text = "", NO_ENTRY},
  {.label = "mixed", .file = "test/circuit-coexist.lang", .text = "\n" NINE,
   .count = 1, .inspect = nine},
  {.label = "wide-after-good", .text =
    "def beforeWide : Nat := 9\n"
    "def wideFlag : Nat -> Flag := fun (n : Nat) => u256Eq (toU256 n) 0x10000000000000000u\n"
    "def wideZero : Path Flag (wideFlag 0) flagNo := refl\n"
    "def wideMax : Path Flag (wideFlag 18446744073709551615) flagNo := refl\n",
   .code = "REFUSE_LOWER", .def = "wideFlag"},
  {.label = "prior-diagnostic", .text = NINE, .prepare = previous,
   .code = "PRIOR", .def = "earlier"},
  {.label = "arena-limit", .text = NINE, .prepare = no_space,
   .code = "OOM", .def = "-"},
  {.label = "classification-depth", .text =
    "def deepType : (x : Nat) -> Nat := fun (x : Nat) => x\n" NINE,
   .prepare = at_depth_limit, .code = "EVAL_DEPTH", .def = "deepType"},
  {.label = "depth-200", .text =
    "def deep : Nat -> Nat := fun (n : Nat) => fold (fun (r : Nat) => natSub r 1) n 199\n",
   .count = 1, .inspect = deep},
  {.label = "depth-201", .text =
    "def deeper : Nat -> Nat := fun (n : Nat) => fold (fun (r : Nat) => natSub r 1) n 200\n",
   .code = "RISCV_DEPTH", .def = "deeper"},
  {.label = "shared-visits", .text =
    "def shared : Nat -> Nat := fun (n : Nat) => fold (fun (r : Nat) => natSub r r) n 19\n",
   .code = "RISCV_LIMIT", .def = "shared"},
  {.label = "visits-524288", .text = TREE NINE, .count = 2, .inspect = visit_limit},
  {.label = "visits-524289", .text = TREE NINE "def over : Nat := 10\n",
   .code = "RISCV_LIMIT", .def = "over"},
  {.label = "entries-1024", .text = "", .definitions = 1024, .count = 1024,
   .inspect = full_table},
  {.label = "entries-1025", .text = "", .definitions = 1025,
   .code = "RISCV_LIMIT", .def = "item1024"},
  {.label = "frame-limit", .text =
    "def many : Flag -> Nat := fun (f : Flag) => fold (fun (r : Nat) => flagIf f r r) 0 8\n",
   .code = "RISCV_LIMIT", .def = "many"},
  {.label = "fits-grid", .file = "examples/fits.lang", .text = "", .mode = CHECK_KIT,
   .count = 9, .inspect = fits_grid},
  {.label = "scalar-grid", .file = "test/rvgrid/scalar.lang", .text = "", .mode = CHECK_GUEST,
   .count = 4, .inspect = scalar_grid},
  {.label = "nested-options", .file = "test/rvcheck/options.lang", .text = "",
   .count = 5, .inspect = options},
  {.label = "carry-branches", .text =
    "def carry : Nat -> Nat -> Nat := fun (a b : Nat) => "
    "option 0 (fun (w : AddFits a b) => 1) (addFits a b)\n",
   .count = 1, .inspect = carry_branches},
  {.label = "multiply-carry", .text =
    "def times : Nat -> Nat -> Nat := fun (a b : Nat) => "
    "option 7 (fun (w : MulFits a b) => natMul a b w) (mulFits a b)\n",
   .count = 1, .inspect = multiply_carry},
  {.label = "guarded-division", .text =
    "def divide : Nat -> Nat -> Nat := fun (a b : Nat) => "
    "option 7 (fun (d : NonZero Nat) => natDiv a d) (nonZero b)\n",
   .count = 1, .inspect = guarded_division},
  {.label = "known-divisors", .text =
    "def zeroCase : Nat -> Nat := fun (n : Nat) => "
    "option 11 (fun (d : NonZero Nat) => natMod n d) (nonZero 0)\n"
    "def half : Nat -> Nat := fun (n : Nat) => "
    "option 11 (fun (d : NonZero Nat) => natDiv n d) (nonZero 2)\n",
   .count = 2, .inspect = known_divisors},
  {.label = "wide-divisor", .text = NINE
    "def wideTest : Nat -> Flag := fun (n : Nat) => "
    "option flagNo (fun (d : NonZero U256) => flagYes) (nonZero (toU256 n))\n",
   .code = "REFUSE_LOWER", .def = "wideTest"},
  {.label = "wide-payload", .text = NINE
    "def wideSome : Flag -> Nat -> Nat := fun (f : Flag) (n : Nat) => "
    "option 0 (fun (x : U256) => 1) (flagIf f (some (toU256 n)) none)\n",
   .code = "REFUSE_LOWER", .def = "wideSome"},
  {.label = "zero-evidence", .text = NINE, .prepare = bad_divisor,
   .code = "REFUSE_LOWER", .def = "nine"},
  {.label = "false-fits", .text = NINE, .prepare = bad_fits,
   .code = "REFUSE_LOWER", .def = "nine"},
  {.label = "map-depth-200", .text = MAPS(196), .count = 1, .inspect = option_edge},
  {.label = "map-depth-201", .text = MAPS(197), .code = "RISCV_DEPTH", .def = "edge"},
  {.label = "option-work-524288", .text = FOREST EDGE SOURCE "\n",
   .count = 8, .inspect = option_work},
  {.label = "option-work-524289", .text = FOREST NINE EDGE SOURCE "\n",
   .code = "RISCV_LIMIT", .def = "edge"},
  {.label = "option-frame-limit", .text =
    "def repeated : Flag -> Nat := fun (f : Flag) => fold (fun (r : Nat) => "
    "option r (fun (x : Nat) => x) (flagIf f (some r) none)) 0 8\n",
   .code = "RISCV_LIMIT", .def = "repeated"},
  {.label = "select-proof", .text =
    "def chooseAdd : Nat -> Nat -> Flag -> Nat := fun (a b : Nat) (f : Flag) => "
    "option 7 (fun (w : AddFits a b) => natAdd a b (flagIf f w w)) (addFits a b)\n"
    "def chooseMul : Nat -> Nat -> Flag -> Nat := fun (a b : Nat) (f : Flag) => "
    "option 7 (fun (w : MulFits a b) => natMul a b "
    "(option w (fun (p : MulFits a b) => p) (flagIf f (some w) none))) (mulFits a b)\n",
   .count = 2, .inspect = select_proof},
  {.label = "map-proof", .text =
    "def mapProof : Nat -> Nat -> Flag -> Nat := fun (a b : Nat) (f : Flag) => "
    "option 7 (fun (p : AddFits a b) => natAdd a b p) "
    "(map (fun (w : AddFits a b) => flagIf f w w) (addFits a b))\n"
    "def mapFallback : Nat -> Nat -> Flag -> Nat := fun (a b : Nat) (f : Flag) => "
    "option 7 (fun (p : AddFits a b) => natAdd a b p) "
    "(map (fun (w : AddFits a b) => option w (fun (q : AddFits a b) => q) "
    "(flagIf f (some w) none)) (addFits a b))\n",
   .count = 2, .inspect = map_proof},
  {.label = "nonzero-choice", .text =
    "def one : NonZero Nat := 1\n"
    "def two : NonZero Nat := 2\n"
    "def nzPick : Flag -> Nat -> Nat := fun (b : Flag) (x : Nat) => "
    "option 7 (fun (d : NonZero Nat) => natDiv 100 d) "
    "(map (fun (dx : NonZero Nat) => flagIf b one dx) (nonZero x))\n"
    "def nzConst : Flag -> Nat -> Nat := fun (b : Flag) (x : Nat) => "
    "option 7 (fun (d : NonZero Nat) => natSub (natDiv 100 d) (nonZeroValue d)) "
    "(map (fun (_ : NonZero Nat) => flagIf b one two) (nonZero x))\n"
    "def nzOpt : Nat -> Nat -> Nat := fun (x y : Nat) => "
    "option 7 (fun (d : NonZero Nat) => natDiv 100 d) "
    "(map (fun (_ : NonZero Nat) => option one (fun (dy : NonZero Nat) => dy) "
    "(nonZero y)) (nonZero x))\n",
   .count = 3, .inspect = nonzero_choice},
  {.label = "mixed-nonzero-zero", .text =
    "def one : NonZero Nat := 1\n"
    "def nzBad : Flag -> Nat -> Nat := fun (b : Flag) (x : Nat) => "
    "option 7 (fun (d : NonZero Nat) => natDiv 100 d) "
    "(map (fun (dx : NonZero Nat) => flagIf b one dx) (nonZero x))\n",
   .prepare = bad_nonzero_choice, .code = "REFUSE_LOWER", .def = "nzBad"}
};

/* Keep a fixture error distinct from a failure of the lowerer. */
static int load_case(const Case *c, Arena *arena, Machine *m, Diag *diag) {
  char source[32768];
  size_t n = 0, len = strlen(c->text);
  unsigned i;
  DeclList decls;
  if (c->file) {
    FILE *fp = fopen(c->file, "rb");
    int ok;
    if (!fp)
      return 0;
    n = fread(source, 1, sizeof source, fp);
    ok = !ferror(fp) && n && feof(fp);
    if (fclose(fp) || !ok)
      return 0;
  }
  for (i = 0; i < c->definitions; i++) {
    int written = snprintf(source + n, sizeof source - n, "def item%u : Nat := %u\n", i, i);
    if (written <= 0 || (size_t)written >= sizeof source - n)
      return 0;
    n += (size_t)written;
  }
  if (len >= sizeof source - n)
    return 0;
  memcpy(source + n, c->text, len + 1);
  return (c->domain
          ? front_load_domain(arena, c->label, c->domain, source, n + len, &decls, diag)
          : front_load(arena, c->label, source, n + len, &decls, diag))
    && check_program(arena, &decls, m, diag, c->mode) && !diag->set;
}

static int check_case(const Case *c) {
  Arena arena;
  Machine m, saved;
  Diag diag;
  IrFunc sentinel = {0};
  IrProgram out = {&sentinel, 1};
  int rc, ok;
  arena_init(&arena, (size_t)1 << 27);
  diag_init(&diag);
  if (!load_case(c, &arena, &m, &diag)) {
    fprintf(stderr, "FAIL rvcheck %s input\n", c->label);
    if (diag.set)
      diag_print(&diag, stderr);
    arena_release(&arena);
    return 0;
  }
  m.def = c->label;
  m.fuel = 0;
  m.lower_time = 1;
  if (c->prepare)
    c->prepare(&m);
  saved = m;
  rc = rv_lower_program(&m, &out);
  if (c->code)
    ok = rc == 1 && diag.set && diag.code && !strcmp(diag.code, c->code)
      && !strcmp(diag.def, c->def) && diag.msg[0] && !out.funcs && !out.func_count;
  else
    ok = rc == 0 && !diag.set && !diag.code && out.funcs && out.funcs != &sentinel
      && out.func_count == c->count && c->inspect && c->inspect(out.funcs);
  if (!ok) {
    fprintf(stderr, "FAIL rvcheck %s lower\n", c->label);
    if (diag.set)
      diag_print(&diag, stderr);
  }
  if (m.def != saved.def || m.fuel != saved.fuel || m.depth != saved.depth
      || m.lower_time != saved.lower_time || m.unfold_on != saved.unfold_on
      || m.accel_off != saved.accel_off || m.fresh != saved.fresh) {
    fprintf(stderr, "FAIL rvcheck %s state\n", c->label);
    ok = 0;
  }
  arena_release(&arena);
  return ok;
}

/* Decode the scalar fragment only. No ELF, guest calls or writer encoders. */
static uint64_t sign_extend(uint32_t n, unsigned bits) {
  uint64_t sign = UINT64_C(1) << (bits - 1);
  return ((uint64_t)n ^ sign) - sign;
}

static uint64_t jump_delta(uint32_t w) {
  return sign_extend(((w >> 31) << 20) | (w & 0xff000u)
                     | (((w >> 20) & 1u) << 11) | (((w >> 21) & 1023u) << 1), 21);
}

static uint64_t branch_delta(uint32_t w) {
  return sign_extend(((w >> 31) << 12) | (((w >> 7) & 1u) << 11)
                     | (((w >> 25) & 63u) << 5) | (((w >> 8) & 15u) << 1), 13);
}

/* Shift one bit at a time to form the top word of the full product. */
static uint64_t product_top(uint64_t x, uint64_t y) {
  uint64_t hi = 0, lo = 0, upper = 0;
  while (y) {
    if (y & 1u) {
      lo += x;
      hi += upper + (lo < x);
    }
    upper = (upper << 1) | (x >> 63);
    x <<= 1;
    y >>= 1;
  }
  return hi;
}

static int alu(uint32_t w, uint64_t x, uint64_t y, uint64_t *out) {
  unsigned f = (w >> 12) & 7u, top = w >> 25;
  uint64_t imm = sign_extend(w >> 20, 12);
  switch (w & 127u) {
    case 0x37:
      *out = sign_extend(w & 0xfffff000u, 32);
      return 1;
    case 0x1b:
      if (f != 0) return 0;
      *out = sign_extend((uint32_t)(x + imm), 32);
      return 1;
    case 0x13:
      if (f == 0) *out = x + imm;
      else if (f == 1 && (w >> 26) == 0) *out = x << (imm & 63u);
      else if (f == 3) *out = x < imm;
      else if (f == 4) *out = x ^ imm;
      else return 0;
      return 1;
    case 0x33:
      if (top == 0 && f == 0) *out = x + y;
      else if (top == 32 && f == 0) *out = x - y;
      else if (top == 0 && f == 3) *out = x < y;
      else if (top == 0 && f == 4) *out = x ^ y;
      else if (top == 0 && f == 7) *out = x & y;
      else if (top == 1 && f == 0) *out = x * y;
      else if (top == 1 && f == 3) *out = product_top(x, y);
      else if (top == 1 && f == 5 && y) *out = x / y;
      else if (top == 1 && f == 7 && y) *out = x % y;
      else return 0;
      return 1;
  }
  return 0;
}

/* Start at a selected entry with valid arguments. Track initialized stack
   words and require a jump to the common epilogue, with sp restored. */
static int execute(const RvText *t, size_t entry, const uint64_t *args, size_t n,
                   unsigned locals, unsigned spills, uint64_t want) {
  uint64_t r[32] = {0}, stack[768] = {0}, low = 6144;
  unsigned char written[768] = {0};
  size_t pc, start, stop, steps = 0;
  size_t frame = 16u * ((locals + 1u) / 2u);
  int ended = 0;
  if (!t->words || !t->entries || entry >= t->entry_count || t->count < 2)
    return 0;
  start = t->entries[entry];
  stop = entry + 1 < t->entry_count ? t->entries[entry + 1] : t->count - 1;
  if (start >= stop || stop >= t->count)
    return 0;
  r[2] = 6144;
  r[3] = 1234;
  r[4] = 5555;
  r[21] = 8192;
  for (pc = start; pc < t->count && ++steps <= t->count;) {
    uint32_t w = t->words[pc], op = w & 127u, f = (w >> 12) & 7u;
    unsigned rd = (w >> 7) & 31u;
    uint64_t x = r[(w >> 15) & 31u], y = r[(w >> 20) & 31u];
    size_t next = pc + 1;
    if (ended ? pc != t->count - 1 : pc < start || pc >= stop)
      return 0;
    if (op == 0x6f || op == 0x63) {
      uint64_t delta = op == 0x6f ? jump_delta(w) : branch_delta(w);
      uint64_t target = 4u * pc + delta;
      if ((target & 3u) || target / 4u <= pc || target / 4u >= t->count)
        return 0;
      if (op == 0x6f) {
        if (rd != 0) return 0;
        next = (size_t)(target / 4u);
        ended = next == t->count - 1;
      } else {
        if (f != 1 || delta != 8) return 0;
        if (x != y) next = (size_t)(target / 4u);
      }
    } else if (op == 3 || op == 0x23) {
      uint32_t bits = op == 3 ? w >> 20 : ((w >> 25) << 5) | rd;
      uint64_t addr = x + sign_extend(bits, 12);
      if (f != 3 || (addr & 7u)) return 0;
      if (addr >= 8200 && addr < 8200 + 8 * n && op == 3) {
        r[rd] = args[(addr - 8200) / 8];
      } else {
        size_t slot;
        if (addr < r[2] || addr >= 6144) return 0;
        if (addr >= 6144 - frame) {
          if (addr >= 6144 - frame + 8u * locals) return 0;
        } else if (addr != r[2]) return 0;
        slot = (size_t)addr / 8;
        if (op == 3) {
          if (!written[slot]) return 0;
          r[rd] = stack[slot];
        } else {
          stack[slot] = y;
          written[slot] = 1;
        }
      }
    } else if (!alu(w, x, y, r + rd)) {
      return 0;
    }
    r[0] = 0;
    if ((r[2] & 15u) || r[2] > 6144) return 0;
    if (r[2] < low) low = r[2];
    pc = next;
  }
  return ended && pc == t->count && r[2] == 6144 && r[3] == 1234 && r[4] == 5555
    && r[21] == 8192 && r[10] == want && (spills == UINT32_MAX
       || low + frame + 16u * spills == 6144);
}

static int error_is(const Diag *d, const char *code, const char *name) {
  return d->set && d->code && !strcmp(d->code, code)
    && !strcmp(d->def, name) && d->msg[0];
}

static int empty_asm(void) {
  Diag d = {0};
  RvAsm a = {.diag = &d};
  int ok = !rv_finish(&a) && error_is(&d, "RISCV_LIMIT", "-") && !a.len;
  free(a.words);
  return ok;
}

static int constant(uint64_t v) {
  Diag d = {0};
  RvAsm a = {.diag = &d};
  uint64_t r[32] = {0};
  int ok;
  size_t i;
  rv_li(&a, 10, v);
  ok = rv_finish(&a);
  for (i = 0; ok && i < a.len; i++) {
    uint32_t w = a.words[i];
    unsigned rd = (w >> 7) & 31u;
    ok = rd == 10 && alu(w, r[(w >> 15) & 31u], r[(w >> 20) & 31u], r + rd);
  }
  free(a.words);
  return ok && !d.set && r[10] == v;
}

static int high_constant(void) {
  return constant(UINT64_C(1) << 63) && constant(UINT64_MAX)
    && constant(UINT64_C(0xfedcba9876543210));
}

static int immediate_edges(void) {
  static const uint64_t edges[] = {
    0, 1, 2047, 2048, 4095, 4096, UINT64_MAX - 2047, UINT64_MAX - 2048,
    0x7ffff7ff, 0x7ffff800, 0x7fffffff, 0x80000000, 0xffffffff,
    UINT64_C(0xffffffff80000000), UINT64_C(0xffffffff7fffffff),
    UINT64_C(0x7fffffffffffffff), UINT64_C(0x0123456789abcdef)
  };
  size_t i;
  for (i = 0; i < sizeof edges / sizeof edges[0]; i++)
    if (!constant(edges[i])) return 0;
  for (i = 0; i < 64; i++) {
    uint64_t bit = UINT64_C(1) << i;
    if (!constant(bit) || !constant(~bit) || !constant(bit - 1)) return 0;
  }
  return 1;
}

static int backward_jump(void) {
  Diag d = {0};
  RvAsm a = {.diag = &d};
  RvLabel back = {0};
  int ok;
  rv_bind(&a, &back);
  rv_li(&a, 10, 5);
  rv_jump(&a, &back);
  ok = rv_finish(&a) && !d.set && a.len == 2 && (a.words[1] & 4095u) == 0x06fu
    && jump_delta(a.words[1]) == UINT64_MAX - 3;
  free(a.words);
  return ok;
}

static int jump_span(void) {
  Diag d = {0};
  RvAsm a = {.diag = &d};
  RvLabel back = {0}, forward = {0};
  int ok;
  rv_bind(&a, &back);
  rv_jump(&a, &forward);
  rv_jump(&a, &forward);
  for (size_t i = 2; i < 262143 && !d.set; i++)
    rv_li(&a, 10, 7);
  rv_bind(&a, &forward);
  rv_jump(&a, &back);
  ok = rv_finish(&a) && !d.set && a.len == 262144
    && (a.words[0] & 4095u) == 0x6fu && jump_delta(a.words[0]) == 1048572
    && (a.words[1] & 4095u) == 0x6fu && jump_delta(a.words[1]) == 1048568
    && (a.words[262143] & 4095u) == 0x6fu
    && jump_delta(a.words[262143]) + 1048572 == 0;
  rv_li(&a, 10, 0);
  ok = ok && a.len == 262144 && !rv_finish(&a) && error_is(&d, "RISCV_LIMIT", "-");
  free(a.words);
  return ok;
}

static int displacement_limits(void) {
  static const int32_t bad_b[] = {-4100, -2, 1, 4094, 4096};
  static const int32_t bad_j[] = {-1048580, 2, 1048574, 1048576};
  Diag d = {0};
  RvAsm a = {.diag = &d};
  size_t i;
  if (branch_delta(rv_b_word(&a, 1, 10, 0, -4096)) + 4096 != 0
      || branch_delta(rv_b_word(&a, 1, 10, 0, 4092)) != 4092
      || jump_delta(rv_j_word(&a, -1048576)) + 1048576 != 0
      || jump_delta(rv_j_word(&a, 1048572)) != 1048572 || d.set)
    return 0;
  for (i = 0; i < sizeof bad_b / sizeof bad_b[0]; i++) {
    diag_init(&d);
    if (rv_b_word(&a, 1, 10, 0, bad_b[i]) || !error_is(&d, "RISCV_LIMIT", "-"))
      return 0;
  }
  for (i = 0; i < sizeof bad_j / sizeof bad_j[0]; i++) {
    diag_init(&d);
    if (rv_j_word(&a, bad_j[i]) || !error_is(&d, "RISCV_LIMIT", "-"))
      return 0;
  }
  return 1;
}

static int label_errors(void) {
  unsigned i;
  for (i = 0; i < 3; i++) {
    Diag d = {0};
    RvAsm a = {.diag = &d};
    RvLabel l = {0};
    int ok;
    rv_jump(&a, &l);
    if (i) rv_bind(&a, &l);
    if (i == 2) {
      rv_li(&a, 10, 1);
      rv_bind(&a, &l);
    }
    ok = !rv_finish(&a) && error_is(&d, "RISCV_LIMIT", "-");
    free(a.words);
    if (!ok) return 0;
  }
  return 1;
}

static int offsets(void) {
  static const int32_t bad[] = {-2056, -1, 4, 2047, 2048};
  Diag d = {0};
  RvAsm a = {.diag = &d};
  size_t i;
  int ok;
  rv_ld(&a, 10, 8, -2048);
  rv_sd(&a, 10, 8, 2040);
  rv_sd(&a, 10, 8, -8);
  ok = rv_finish(&a) && !d.set && a.len == 3 && a.words[0] == 0x80043503u
    && a.words[1] == 0x7ea43c23u && a.words[2] == 0xfea43c23u;
  for (i = 0; ok && i < sizeof bad / sizeof bad[0]; i++) {
    diag_init(&d);
    rv_ld(&a, 10, 8, bad[i]);
    ok = error_is(&d, "RISCV_LIMIT", "-") && a.len == 3;
    diag_init(&d);
    rv_sd(&a, 10, 8, bad[i]);
    ok = ok && error_is(&d, "RISCV_LIMIT", "-") && a.len == 3;
  }
  free(a.words);
  return ok;
}

typedef struct {
  size_t entry;
  uint64_t args[32], value;
} Call;

static int checked_calls(const char *label, const Call *calls, size_t count) {
  Arena arena;
  Machine machine;
  Diag d = {0};
  IrProgram p = {0};
  RvText t = {0};
  size_t i;
  int ok = 0;
  arena_init(&arena, (size_t)1 << 27);
  for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    const Case *c = cases + i;
    if (strcmp(c->label, label)) continue;
    ok = load_case(c, &arena, &machine, &d) && !rv_lower_program(&machine, &p)
      && p.func_count == c->count && !rv_write_text(&p, &t, &d)
      && !d.set && t.entry_count == p.func_count;
    break;
  }
  for (i = 0; ok && i < count; i++) {
    size_t j = calls[i].entry;
    ok = j < p.func_count && execute(&t, j, calls[i].args, p.funcs[j].param_count,
                                    p.funcs[j].local_count, UINT32_MAX, calls[i].value);
  }
  rv_text_free(&t);
  arena_release(&arena);
  return ok;
}

#define RUN_CASES(label, rows) checked_calls(label, rows, sizeof rows / sizeof rows[0])

static int sub_underflow(void) {
  static const Call rows[] = {{0, {3, 5}, 0}, {0, {0, UINT64_MAX}, 0}};
  return RUN_CASES("entries", rows);
}

static int unsigned_ops(void) {
  static const Call rows[] = {
    {0, {UINT64_MAX, 1}, UINT64_MAX - 1}, {0, {5, 5}, 0},
    {1, {UINT64_MAX}, 0}, {1, {100}, 1}, {1, {0}, 1},
    {2, {0, 3, UINT64_MAX}, UINT64_MAX}, {2, {1, 3, UINT64_MAX}, 3}
  };
  return RUN_CASES("entries", rows);
}

static int overflow_paths(void) {
  static const Call rows[] = {
    {0, {0}, UINT64_MAX}, {1, {0}, UINT64_MAX}, {2, {0}, 0},
    {3, {UINT64_MAX, 0}, UINT64_MAX}, {3, {UINT64_MAX, 1}, 7},
    {4, {UINT64_MAX, 1}, UINT64_MAX}, {4, {UINT64_MAX, 2}, 7},
    {5, {1, UINT64_MAX}, 0}, {5, {1, UINT64_MAX - 1}, 1},
    {6, {4294967295u, UINT64_C(4294967298)}, 0},
    {6, {4294967295u, UINT64_C(4294967297)}, 1},
    {7, {10, 25}, 35}, {7, {UINT64_MAX, UINT64_MAX}, 7},
    {8, {3, UINT64_C(6148914691236517205)}, UINT64_MAX},
    {8, {UINT64_C(4294967296), UINT64_C(4294967296)}, 7}
  };
  return RUN_CASES("fits-grid", rows);
}

static int option_paths(void) {
  static const Call rows[] = {
    {0, {1, 4}, 4}, {0, {0, 4}, 17},
    {1, {1, 0, 10}, 1}, {1, {1, 1, 10}, 0}, {1, {0, 0, 10}, 0},
    {2, {0, 0, 12}, 5}, {2, {1, 0, 12}, 13}, {2, {1, 1, 12}, 12},
    {3, {4, 6}, 20}, {3, {UINT64_MAX, 1}, 23}, {3, {UINT64_MAX >> 1, 1}, 23},
    {4, {11, 0}, 19}, {4, {10, 5}, 19}, {4, {11, 5}, 5}
  };
  return RUN_CASES("nested-options", rows);
}

static int nonzero_paths(void) {
  static const Call rows[] = {
    {0, {1, 5}, 100}, {0, {0, 5}, 20}, {0, {1, 0}, 7},
    {1, {1, 5}, 99}, {1, {0, 5}, 48}, {1, {0, 0}, 7},
    {2, {5, 0}, 100}, {2, {5, 4}, 25}, {2, {0, 4}, 7}
  };
  return RUN_CASES("nonzero-choice", rows);
}

static int scalar_paths(void) {
  Call rows[] = {
    {0, {9, 0}, 7}, {0, {UINT64_MAX, 2}, UINT64_MAX >> 1},
    {1, {9, 0}, 7}, {1, {UINT64_MAX, 2}, 1}, {2, {9}, 1}, {2, {8}, 0},
    {3, {0}, 31}, {3, {1}, 1}
  };
  size_t i;
  for (i = 1; i < 32; i++) rows[6].args[i] = rows[7].args[i] = i;
  return RUN_CASES("scalar-grid", rows);
}

static int rejected(const IrProgram *p, const char *code, const char *name) {
  uint32_t word = 0;
  size_t entry = 0;
  RvText out = {.words = &word, .count = 1, .entries = &entry, .entry_count = 1};
  Diag d = {0};
  int rc = rv_write_text(p, &out, &d);
  int ok = rc == 1 && error_is(&d, code, name)
    && !out.words && !out.entries && !out.count && !out.entry_count;
  if (out.words != &word && out.entries != &entry) rv_text_free(&out);
  return ok;
}

static int accepted(const IrProgram *p, unsigned spills, uint64_t want) {
  Diag d = {0};
  RvText t = {0};
  int ok = !rv_write_text(p, &t, &d) && !d.set && t.entry_count == p->func_count
    && t.entries && !t.entries[0] && t.words && t.count && t.count <= 262144
    && execute(&t, 0, NULL, 0, p->funcs[0].local_count, spills, want);
  rv_text_free(&t);
  return ok && !t.entries && !t.words && !t.count && !t.entry_count;
}

static const IrExpr zero = {.kind = IR_EXPR_CONST}, one = {.kind = IR_EXPR_CONST, .value = 1};
static const IrStmt ret_one = {.kind = IR_STMT_RETURN, .expr = &one};
static const IrStmt *const single[] = {&ret_one};

static IrFunc simple(void) {
  return (IrFunc){.name = "f", .result = IR_SCALAR_NAT, .body = {single, 1}};
}

static int module_bounds(void) {
  IrFunc fs[1024];
  char names[1024][16];
  IrProgram p = {fs, 0};
  size_t i;
  if (!rejected(NULL, "REFUSE_LOWER", "-") || !rejected(&p, "REFUSE_LOWER", "-"))
    return 0;
  p.func_count = 1025;
  if (!rejected(&p, "RISCV_LIMIT", "-")) return 0;
  for (i = 0; i < 1024; i++) {
    snprintf(names[i], sizeof names[i], "f%u", (unsigned)i);
    fs[i] = simple();
    fs[i].name = names[i];
  }
  p.func_count = 1024;
  if (!accepted(&p, 0, 1)) return 0;
  fs[1023].name = names[0];
  if (!rejected(&p, "REFUSE_LOWER", "f0")) return 0;
  fs[1023].name = names[1023];
  fs[1023].body.items = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f1023")) return 0;
  p.funcs = NULL;
  return rejected(&p, "REFUSE_LOWER", "-");
}

static int signatures(void) {
  IrScalar params[32] = {IR_SCALAR_NAT};
  char name[257];
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  f.name = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "-")) return 0;
  f.name = "";
  if (!rejected(&p, "RISCV_LIMIT", "-")) return 0;
  f.name = "9bad";
  if (!rejected(&p, "REFUSE_LOWER", "-")) return 0;
  f.name = "bad?";
  if (!rejected(&p, "REFUSE_LOWER", "-")) return 0;
  memset(name, 'a', sizeof name);
  memcpy(name, "_0'", 3);
  name[255] = 0;
  f.name = name;
  if (!accepted(&p, 0, 1)) return 0;
  name[255] = 'x';
  name[256] = 0;
  if (!rejected(&p, "RISCV_LIMIT", "-")) return 0;
  f.name = "f";
  f.param_count = f.local_count = 33;
  f.params = params;
  if (!rejected(&p, "RISCV_LIMIT", "f")) return 0;
  f.param_count = 32;
  f.local_count = 31;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  f.local_count = 32;
  f.params = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  f.params = params;
  params[31] = IR_SCALAR_U256;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  params[31] = (IrScalar)999;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  params[31] = IR_SCALAR_FLAG;
  f.result = IR_SCALAR_ADDR;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  f.result = (IrScalar)999;
  return rejected(&p, "REFUSE_LOWER", "f");
}

static int bad_nodes(void) {
  static const IrExprKind kinds[] = {IR_EXPR_LOAD, IR_EXPR_WORD, IR_EXPR_ENV,
                                    IR_EXPR_SLOAD, (IrExprKind)999};
  static const IrOp ops[] = {IR_OP_WORD_ADD, IR_OP_WORD_MUL, IR_OP_KECCAK, IR_OP_OR,
                             IR_OP_LT, IR_OP_MIN, (IrOp)999};
  static const IrStmtKind statements[] = {IR_STMT_ALLOC, IR_STMT_CALL, IR_STMT_REPEAT,
    IR_STMT_WHILE, IR_STMT_SSTORE, IR_STMT_REFUSE, IR_STMT_STOP, IR_STMT_LOG, (IrStmtKind)999};
  IrExpr e = {.left = &one, .right = &one};
  IrStmt s = {.kind = IR_STMT_RETURN, .expr = &e};
  const IrStmt *items[] = {&s, &ret_one};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  size_t i;
  f.body.items = items;
  for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
    e.kind = kinds[i];
    if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  }
  e.kind = IR_EXPR_BINARY;
  for (i = 0; i < sizeof ops / sizeof ops[0]; i++) {
    e.op = ops[i];
    if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  }
  e.op = IR_OP_SUB;
  e.left = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  e.left = &one;
  e.right = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  s.expr = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  s.expr = &one;
  f.local_count = 1;
  f.body.count = 2;
  for (i = 0; i < sizeof statements / sizeof statements[0]; i++) {
    s.kind = statements[i];
    if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  }
  items[0] = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  f.body.count = SIZE_MAX;
  return rejected(&p, "RISCV_LIMIT", "f");
}

static int path_checks(void) {
  IrExpr read = {.kind = IR_EXPR_LOCAL};
  IrStmt set = {.kind = IR_STMT_SET, .expr = &one};
  IrStmt ret = {.kind = IR_STMT_RETURN, .expr = &read};
  const IrStmt *arm[] = {&set};
  IrStmt test = {.kind = IR_STMT_IF, .expr = &one, .body = {arm, 1}};
  const IrStmt *items[] = {&test, &ret, &ret_one};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  f.local_count = 1;
  f.body = (IrBlock){items, 2};
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0; /* One arm omits SET. */
  items[1] = &set;
  f.body.count = 3;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  f.body.count = 2;
  items[1] = &ret;
  test.otherwise = (IrBlock){single, 1};
  if (!accepted(&p, 0, 1)) return 0; /* One arm returns early. */
  test.otherwise = test.body;
  if (!accepted(&p, 0, 1)) return 0;
  test.otherwise.items = NULL;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  test.body = test.otherwise = (IrBlock){single, 1};
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0; /* Unreachable suffix. */
  f.body.count = 1;
  if (!accepted(&p, 0, 1)) return 0;
  test.expr = &zero;
  if (!accepted(&p, 0, 1)) return 0;
  test.body = (IrBlock){arm, 1};
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  items[0] = &set;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  items[1] = &set;
  f.body.count = 3;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  f.body.count = 2;
  items[1] = &ret;
  set.expr = &read;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  set.expr = &one;
  read.local = 1;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  set.local = 1;
  items[1] = &ret_one;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  set.local = 0;
  f.params = (IrScalar[]){IR_SCALAR_NAT};
  f.param_count = 1;
  return rejected(&p, "REFUSE_LOWER", "f");
}

static int divisors(void) {
  IrExpr x = {.kind = IR_EXPR_LOCAL}, y = {.kind = IR_EXPR_LOCAL, .local = 1};
  IrExpr eq = {.kind = IR_EXPR_BINARY, .op = IR_OP_EQ, .left = &y, .right = &zero};
  IrExpr value = {.kind = IR_EXPR_BINARY, .op = IR_OP_DIV, .left = &x, .right = &y};
  IrStmt ret = {.kind = IR_STMT_RETURN, .expr = &value};
  const IrStmt *other[] = {&ret};
  IrStmt test = {.kind = IR_STMT_IF, .expr = &eq, .body = {single, 1}, .otherwise = {other, 1}};
  const IrStmt *items[] = {&test};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  Diag d = {0};
  f.params = (IrScalar[]){IR_SCALAR_NAT, IR_SCALAR_NAT};
  f.param_count = f.local_count = 2;
  f.body.items = items;
  if (!rv_check_ir(&p, &d) || d.set) return 0;
  value.right = &x;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  value.right = &y;
  test.body = test.otherwise;
  test.otherwise = (IrBlock){single, 1};
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  items[0] = &ret;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  value.op = IR_OP_MOD;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  value.right = &zero;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  value.op = IR_OP_DIV;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  value.right = &one;
  return rv_check_ir(&p, &d) && !d.set;
}

static int frame_spills(void) {
  IrExpr saved = {.kind = IR_EXPR_LOCAL, .local = 254};
  IrExpr high = {.kind = IR_EXPR_CONST, .value = 99};
  IrExpr diff = {.kind = IR_EXPR_BINARY, .op = IR_OP_SUB, .left = &saved, .right = &one};
  IrExpr calc = {.kind = IR_EXPR_BINARY, .op = IR_OP_SUB, .left = &high, .right = &diff};
  IrStmt set = {.kind = IR_STMT_SET, .expr = &high, .local = 254};
  IrStmt ret = {.kind = IR_STMT_RETURN, .expr = &calc};
  IrStmt first = {.kind = IR_STMT_SET, .expr = &one};
  const IrStmt *items[] = {&first, &set, &ret};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  f.local_count = 255;
  f.body = (IrBlock){items, 3};
  if (!accepted(&p, 2, 1)) return 0;
  f.local_count = 256;
  return rejected(&p, "RISCV_LIMIT", "f");
}

static int depth_bound(void) {
  IrExpr chain[198];
  IrStmt ret = ret_one;
  const IrStmt *items[] = {&ret};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  size_t i;
  f.body.items = items;
  /* Root block, RETURN, 197 binaries and a leaf give 200 nodes. */
  for (i = 0; i < 198; i++)
    chain[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                        .left = &one, .right = i ? chain + i - 1 : &one};
  ret.expr = &chain[196];
  if (!accepted(&p, 197, 0)) return 0;
  ret.expr = &chain[197];
  if (!rejected(&p, "RISCV_DEPTH", "f")) return 0;
  chain[197].right = &chain[197];
  return rejected(&p, "RISCV_DEPTH", "f");
}

/* Each full tree has 2^(k+1)-1 visits. The second tree omits one fork.
   Check the traversal by itself since its code would exceed the text cap. */
static int work_bound(void) {
  IrExpr full[18], thin[18];
  IrStmt a = ret_one, b = ret_one, c = ret_one;
  const IrStmt *items[] = {&a, &b, &c};
  IrFunc fs[3];
  IrProgram p = {fs, 2};
  Diag d = {0};
  size_t i;
  full[0] = thin[1] = one;
  for (i = 1; i <= 17; i++) {
    full[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                       .left = &full[i - 1], .right = &full[i - 1]};
    if (i > 1) {
      thin[i] = full[i];
      thin[i].left = &thin[i - 1];
    }
  }
  for (i = 0; i < 3; i++) {
    fs[i] = simple();
    fs[i].name = i == 0 ? "a" : i == 1 ? "b" : "c";
    fs[i].body.items = items + i;
  }
  a.expr = &full[17];
  b.expr = &thin[17];
  if (!rv_check_ir(&p, &d) || d.set) return 0; /* 262145 + 262143 */
  b.expr = &thin[16];
  c.expr = &full[16];
  p.func_count = 3; /* 262145 + 131071 + 131073 */
  return !rv_check_ir(&p, &d) && error_is(&d, "RISCV_LIMIT", "c")
    && rejected(&p, "RISCV_LIMIT", "c");
}

static int text_limit(void) {
  IrExpr tree[17];
  IrStmt ret = ret_one;
  const IrStmt *items[] = {&ret};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  size_t i;
  tree[0] = one;
  for (i = 1; i < 17; i++)
    tree[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                       .left = &tree[i - 1], .right = &tree[i - 1]};
  f.body.items = items;
  ret.expr = &tree[16];
  return rejected(&p, "RISCV_LIMIT", "f");
}

static int distant_arm(void) {
  IrExpr tree[10];
  IrStmt ret = ret_one;
  const IrStmt *body[] = {&ret};
  IrStmt test = {.kind = IR_STMT_IF, .expr = &zero,
                 .body = {body, 1}, .otherwise = {single, 1}};
  const IrStmt *items[] = {&test};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  size_t i;
  tree[0] = one;
  for (i = 1; i < 10; i++)
    tree[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                       .left = &tree[i - 1], .right = &tree[i - 1]};
  ret.expr = &tree[9];
  f.body.items = items;
  if (!accepted(&p, 0, 1)) return 0;
  test.expr = &one;
  return accepted(&p, 9, 0);
}

static int flag_range(void) {
  IrExpr bad = {.kind = IR_EXPR_CONST, .value = 2};
  IrStmt s = {.kind = IR_STMT_RETURN, .expr = &bad};
  const IrStmt *items[] = {&s};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  f.result = IR_SCALAR_FLAG;
  f.body.items = items;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  s.kind = IR_STMT_IF;
  s.body = s.otherwise = (IrBlock){single, 1};
  return rejected(&p, "REFUSE_LOWER", "f");
}

static int op_before_child(void) {
  IrExpr e = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_ADD, .right = &one};
  IrStmt ret = {.kind = IR_STMT_RETURN, .expr = &e};
  const IrStmt *items[] = {&ret};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  f.body.items = items;
  e.left = &e;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  e.op = (IrOp)999;
  return rejected(&p, "REFUSE_LOWER", "f");
}

static int joined_witness(void) {
  IrExpr dest = {.kind = IR_EXPR_LOCAL};
  IrExpr quotient = {.kind = IR_EXPR_BINARY, .op = IR_OP_DIV, .left = &one, .right = &dest};
  IrStmt yes = {.kind = IR_STMT_SET, .expr = &one}, no = yes;
  const IrStmt *left[] = {&yes}, *right[] = {&no};
  IrStmt choose = {.kind = IR_STMT_IF, .expr = &one, .body = {left, 1}, .otherwise = {right, 1}};
  IrStmt ret = {.kind = IR_STMT_RETURN, .expr = &quotient};
  const IrStmt *items[] = {&choose, &ret};
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  f.body = (IrBlock){items, 2};
  f.local_count = 1;
  if (!accepted(&p, 1, 1)) return 0;
  no.expr = &zero;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  quotient.op = IR_OP_MOD;
  return rejected(&p, "REFUSE_LOWER", "f");
}

static int signed_range(void) {
  Diag d = {0};
  RvAsm a = {.diag = &d};
  int ok;
  rv_addi(&a, 10, 11, -2048);
  rv_addi(&a, 10, 11, 2047);
  ok = !d.set && a.len == 2 && a.words[0] == 0x80058513u && a.words[1] == 0x7ff58513u;
  rv_addi(&a, 10, 11, -2049);
  ok = ok && error_is(&d, "RISCV_LIMIT", "-") && a.len == 2;
  diag_init(&d);
  rv_addi(&a, 10, 11, 2048);
  ok = ok && error_is(&d, "RISCV_LIMIT", "-") && a.len == 2;
  free(a.words);
  return ok;
}

/* Three entries and a shared epilogue take ten words plus nine per SUB.
   Use exactly 29127 leaves for 262144 words, then add one word. */
static int text_span(void) {
  IrExpr full[15], tail[15], longer = {.kind = IR_EXPR_CONST, .value = 2049};
  IrStmt ret = ret_one, last = ret_one;
  const IrStmt *items[] = {&ret, &ret_one, &last};
  IrFunc fs[] = {simple(), simple(), simple()};
  IrProgram p = {fs, 3};
  RvText t = {0};
  Diag d = {0};
  int ok;
  unsigned i;
  full[0] = tail[0] = zero;
  for (i = 1; i < 15; i++) {
    full[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                       .left = &full[i - 1], .right = &full[i - 1]};
    tail[i] = tail[i - 1];
    if ((29127u >> i) & 1u)
      tail[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                         .left = &full[i], .right = &tail[i - 1]};
  }
  ret.expr = &tail[14];
  fs[1].name = "second";
  fs[2].name = "third";
  for (i = 0; i < 3; i++) fs[i].body.items = items + i;
  ok = !rv_write_text(&p, &t, &d) && !d.set && t.count == 262144 && t.entry_count == 3
    && execute(&t, 0, NULL, 0, 0, UINT32_MAX, 0) && execute(&t, 2, NULL, 0, 0, 0, 1);
  rv_text_free(&t);
  last.expr = &longer;
  return ok && rejected(&p, "RISCV_LIMIT", "-");
}

static int first_error(void) {
  IrFunc fs[] = {simple(), simple()};
  IrProgram p = {fs, 2};
  Diag d = {0};
  RvText t = {0};
  fs[0].body.count = 0;
  fs[1].name = "late";
  fs[1].local_count = 256;
  if (!rejected(&p, "REFUSE_LOWER", "f")) return 0;
  diag_fail(&d, "PRIOR", "before", "keep");
  return rv_write_text(&p, &t, &d) == 1 && error_is(&d, "PRIOR", "before")
    && !strcmp(d.msg, "keep") && !t.words && !t.entries && !t.count && !t.entry_count;
}

static const struct {
  const char *label;
  int (*run)(void);
} instruction_cases[] = {
  {"empty-assembler", empty_asm},
  {"high-constant", high_constant},
  {"immediate-edges", immediate_edges},
  {"backward-jump", backward_jump},
  {"jump-span", jump_span},
  {"displacements", displacement_limits},
  {"label-errors", label_errors},
  {"stack-offsets", offsets},
  {"sub-underflow", sub_underflow},
  {"unsigned-ops", unsigned_ops},
  {"overflow-paths", overflow_paths},
  {"option-paths", option_paths},
  {"nonzero-paths", nonzero_paths},
  {"scalar-paths", scalar_paths},
  {"module-bounds", module_bounds},
  {"signatures", signatures},
  {"bad-nodes", bad_nodes},
  {"path-checks", path_checks},
  {"divisors", divisors},
  {"frame-spills", frame_spills},
  {"ir-depth", depth_bound},
  {"ir-work", work_bound},
  {"text-limit", text_limit},
  {"distant-arm", distant_arm},
  {"flag-range", flag_range},
  {"op-before-child", op_before_child},
  {"joined-witness", joined_witness},
  {"signed-range", signed_range},
  {"text-span", text_span},
  {"first-error", first_error}
};

static int check_instructions(size_t scalar_count) {
  size_t n = sizeof instruction_cases / sizeof instruction_cases[0], i, j, passed = 0;
  if (n != 30) {
    fprintf(stderr, "FAIL rvcheck instruction count %zu\n", n);
    return 0;
  }
  for (i = 0; i < n; i++) {
    const char *label = instruction_cases[i].label;
    for (j = 0; j < scalar_count + i; j++) {
      const char *old = j < scalar_count ? cases[j].label : instruction_cases[j - scalar_count].label;
      if (!strcmp(label, old)) {
        fprintf(stderr, "FAIL rvcheck duplicate %s\n", label);
        return 0;
      }
    }
    if (instruction_cases[i].run())
      passed++;
    else
      fprintf(stderr, "FAIL rvcheck %s instructions\n", label);
  }
  printf("rvcheck: %zu/%zu instruction checks passed\n", passed, n);
  return passed == n;
}

/* Read fields byte by byte. The expectations below do not call an
   assembler or use the writer's layout constants. */
static uint32_t le32(const unsigned char *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8
    | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t le64(const unsigned char *p) {
  return le32(p) | (uint64_t)le32(p + 4) << 32;
}

static int hex_equal(const unsigned char *p, size_t n, const char *hex) {
  static const char digits[] = "0123456789abcdef";
  size_t i;
  for (i = 0; i < n; i++)
    if (*hex++ != digits[p[i] >> 4] || *hex++ != digits[p[i] & 15]) return 0;
  return !*hex;
}

static int digest_is(const unsigned char *p, size_t n, const char *hex) {
  unsigned char hash[32];
  sha256(p, n, hash);
  return hex_equal(hash, sizeof hash, hex);
}

static int vector_bytes(unsigned row, unsigned char record[24], unsigned char hash[32]) {
  static const struct {
    uint64_t field[3];
    const char *bytes, *digest;
  } vectors[] = {
    {{0, 0, 0}, "000000000000000000000000000000000000000000000000",
     "9d908ecfb6b256def8b49a7c504e6c889c4b0e41fe6ce3e01863dd7b61a20aa0"},
    {{1, 0, 0}, "010000000000000000000000000000000000000000000000",
     "32edb6022c0921d99aa347e9cda5dc2db413f5574eebaaa8592234308ffebd2b"},
    {{2, 1, 0}, "020000000000000001000000000000000000000000000000",
     "b3db6650e4598ca51942f83e2b5f5adc1d65b806fb1224619d7c385d3642de1c"},
    {{UINT64_MAX, 2, 0}, "ffffffffffffffff02000000000000000000000000000000",
     "6d9f105891c4028fe6ab3ab927f46aca0444dc5f9936b13ca786a4359109a468"},
    {{2, 0, UINT64_C(72623859790382856)}, "020000000000000000000000000000000807060504030201",
     "614abecc1640c01ca4fd161755cae1d285e475db8f30bad52943778e1823bacd"}
  };
  static const uint32_t words[] = {
    0xccbe4a61u, 0x1cc04016u, 0x1716fda4u, 0xd2e1ca55u,
    0xdb75e485u, 0xd5ba308fu, 0x8e774329u, 0xcdba2318u
  };
  unsigned i;
  if (row >= sizeof vectors / sizeof vectors[0]) return 0;
  for (i = 0; i < 24; i++)
    record[i] = (unsigned char)(vectors[row].field[i / 8] >> (8 * (i % 8)));
  if (!hex_equal(record, 24, vectors[row].bytes)) return 0;
  sha256(record, 24, hash);
  if (row == 4)
    for (i = 0; i < 8; i++)
      if (le32(hash + 4 * i) != words[i]) return 0;
  return hex_equal(hash, 32, vectors[row].digest);
}

static int record_vector(unsigned row) {
  unsigned char record[24], hash[32];
  return vector_bytes(row, record, hash);
}

typedef struct {
  unsigned char *p;
  size_t size, words, ro, start;
} Image;

/* Bound the physical reads even if a header is wrong. */
static int capture_image(const IrProgram *p, Image *im) {
  Diag d = {0};
  FILE *fp = tmpfile();
  long len;
  int ok;
  if (!fp) return 0;
  ok = rv_write_elf(p, fp, &d) == 0 && !d.set && !ferror(fp)
    && (len = ftell(fp)) >= 4096 && len <= 1360188 && !fseek(fp, 0, SEEK_SET);
  if (ok) {
    im->size = (size_t)len;
    im->p = malloc(im->size);
    ok = im->p && fread(im->p, 1, im->size, fp) == im->size && !ferror(fp);
  }
  if (fclose(fp) || !ok) return 0;
  {
    uint64_t t = le64(im->p + 96), entry = le64(im->p + 24);
    if (!t || t > 1048576 || t % 4 || entry < 0x78001000u || entry % 4
        || entry - 0x78001000u >= t) return 0;
    im->words = (size_t)t / 4;
    im->start = (size_t)(entry - 0x78001000u) / 4;
    im->ro = 4096 + (((size_t)t + 4095) / 4096) * 4096;
    return im->size >= im->ro + 288 + 28;
  }
}

static int zeros_at(const unsigned char *p, size_t n) {
  while (n) if (p[--n]) return 0;
  return 1;
}

static int segment(const unsigned char *p, unsigned type, unsigned flags, size_t off,
                   uint64_t addr, size_t size, size_t mem, unsigned align) {
  return le32(p) == type && le32(p + 4) == flags && le64(p + 8) == off
    && le64(p + 16) == addr && le64(p + 24) == addr && le64(p + 32) == size
    && le64(p + 40) == mem && le64(p + 48) == align;
}

static int layout(const Image *im) {
  const unsigned char *p = im->p;
  size_t t = im->words * 4, ro = im->ro, note = ro + 288, n = im->size - note;
  static const unsigned char ident[24] = {
    127, 'E', 'L', 'F', 2, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 243, 0, 1, 0, 0, 0
  };
  return !memcmp(p, ident, sizeof ident) && le64(p + 32) == 64 && zeros_at(p + 40, 12)
    && le32(p + 52) == 0x00380040 && le64(p + 56) == 4
    && segment(p + 64, 1, 5, 4096, 0x78001000, t, t, 4096)
    && segment(p + 120, 1, 4, ro, 0x78000000 + ro, 288, 288, 4096)
    && segment(p + 176, 1, 6, 0, 0x78001000 + ro, 0, 280, 4096)
    && segment(p + 232, 4, 4, note, 0, n, n, 4)
    && zeros_at(p + 288, 4096 - 288) && zeros_at(p + 4096 + t, ro - 4096 - t)
    && digest_is(p + ro, 288, "8f7e30321563de2d1e1be90ba64a95f7f77015f9a8d0493c15c2770de7e9d190");
}

/* The expected rows come from checked signatures or a synthetic module.
   Do not use lengths from the image to advance the cursor. */
static int note_rows(const Image *im, const IrProgram *p, size_t expected) {
  const unsigned char *q = im->p + im->ro + 288;
  size_t left = im->size - im->ro - 288, i, j;
  if (left != 20 + expected || le32(q) != 8 || le32(q + 4) != expected || le32(q + 8) != 1
      || memcmp(q + 12, "TRUSTEE", 8) || le32(q + 20) != 1 || le32(q + 24) != p->func_count)
    return 0;
  q += 28;
  left -= 28;
  for (i = 0; i < p->func_count; i++) {
    const IrFunc *f = &p->funcs[i];
    size_t len = strlen(f->name), args = f->param_count;
    size_t name_pad = (4 - len % 4) % 4, arg_pad = (4 - args % 4) % 4;
    size_t bytes = 12 + len + name_pad + args + arg_pad;
    if (left < bytes || le32(q) != len || memcmp(q + 4, f->name, len)
        || !zeros_at(q + 4 + len, name_pad)) return 0;
    q += 4 + len + name_pad;
    if (le32(q) != args || le32(q + 4) != (unsigned)(f->result == IR_SCALAR_FLAG)) return 0;
    for (j = 0; j < args; j++)
      if (q[8 + j] != (f->params[j] == IR_SCALAR_FLAG)) return 0;
    if (!zeros_at(q + 8 + args, arg_pad)) return 0;
    q += 8 + args + arg_pad;
    left -= bytes;
  }
  return left == 0;
}

static uint32_t insn(const Image *im, size_t pc) {
  return pc < im->words ? le32(im->p + 4096 + 4 * pc) : 0;
}

static int imm_is(uint32_t w, unsigned op, unsigned f, unsigned rd, unsigned x, int v) {
  return (w & 127) == op && ((w >> 12) & 7) == f && ((w >> 7) & 31) == rd
    && ((w >> 15) & 31) == x && sign_extend(w >> 20, 12) == (uint64_t)v;
}

static int plus_is(uint32_t w, unsigned rd, unsigned x, int v) {
  return imm_is(w, 19, 0, rd, x, v);
}

static int store_is(uint32_t w, unsigned f, unsigned src, unsigned base, unsigned off) {
  return (w & 127) == 35 && ((w >> 12) & 7) == f && ((w >> 20) & 31) == src
    && ((w >> 15) & 31) == base && ((w >> 25) * 32 + ((w >> 7) & 31)) == off;
}

static int skip_is(uint32_t w, unsigned f, unsigned x, unsigned y) {
  return (w & 127) == 99 && ((w >> 12) & 7) == f && ((w >> 15) & 31) == x
    && ((w >> 20) & 31) == y && branch_delta(w) == 8;
}

static size_t jump_to(const Image *im, size_t pc) {
  uint32_t w = insn(im, pc);
  uint64_t dst = 4 * pc + jump_delta(w);
  if ((w & 4095) != 111 || dst % 4 || dst / 4 >= im->words) return im->words;
  return (size_t)(dst / 4);
}

static int call_is(const Image *im, size_t pc, int code) {
  return plus_is(insn(im, pc), 5, 0, code) && insn(im, pc + 1) == 0x73;
}

static size_t site(const Image *im, int code) {
  size_t i;
  for (i = 0; i < im->words; i++)
    if (call_is(im, i, code)) break;
  return i;
}

static int public_record(const Image *im) {
  size_t w = site(im, 2), i;
  if (w < 15 || w == im->words) return 0;
  i = w - 15;
  return plus_is(insn(im, i), 2, 8, 0)
    && plus_is(insn(im, i + 1), 11, 0, 0) && jump_to(im, i + 2) == i + 9
    && plus_is(insn(im, i + 3), 11, 0, 1) && plus_is(insn(im, i + 4), 10, 0, 0)
    && jump_to(im, i + 5) == i + 9
    && plus_is(insn(im, i + 6), 22, 0, -1) && plus_is(insn(im, i + 7), 11, 0, 2)
    && plus_is(insn(im, i + 8), 10, 0, 0)
    && store_is(insn(im, i + 9), 3, 22, 3, 0) && store_is(insn(im, i + 10), 3, 11, 3, 8)
    && store_is(insn(im, i + 11), 3, 10, 3, 16);
}

static int public_write(const Image *im) {
  size_t w = site(im, 2);
  return w >= 3 && w < im->words && plus_is(insn(im, w - 3), 10, 0, 13)
    && plus_is(insn(im, w - 2), 11, 3, 0) && plus_is(insn(im, w - 1), 12, 0, 24);
}

static int startup(const Image *im, size_t bad) {
  size_t i = im->start;
  uint32_t a = 0x78000000u + (uint32_t)im->ro;
  return insn(im, i) == 0x78000137u && insn(im, i + 1) == a + 4096 + 0x1b7
    && insn(im, i + 2) == a + 0x237 && insn(im, i + 3) == a + 8192 + 0xab7
    && call_is(im, i + 4, 240) && plus_is(insn(im, i + 6), 20, 5, 0)
    && imm_is(insn(im, i + 7), 19, 7, 6, 20, 7) && skip_is(insn(im, i + 8), 0, 6, 0)
    && jump_to(im, i + 9) == bad && plus_is(insn(im, i + 10), 6, 20, -8)
    && imm_is(insn(im, i + 11), 19, 3, 6, 6, 257) && skip_is(insn(im, i + 12), 1, 6, 0)
    && jump_to(im, i + 13) == bad && plus_is(insn(im, i + 14), 10, 21, 0)
    && plus_is(insn(im, i + 15), 11, 20, 0) && call_is(im, i + 16, 241)
    && imm_is(insn(im, i + 18), 3, 3, 22, 21, 0);
}

static int dispatch_paths(const Image *im, const IrProgram *p) {
  size_t w = site(im, 2), i = im->start + 19, entry, next = 0;
  if (w < 15 || w == im->words || !startup(im, w - 9)) return 0;
  for (entry = 0; entry < p->func_count; entry++, i += 3) {
    const IrFunc *f = p->funcs + entry;
    size_t j, g = jump_to(im, i + 2);
    if (!plus_is(insn(im, i), 6, 0, (int)entry) || !skip_is(insn(im, i + 1), 1, 22, 6)
        || !plus_is(insn(im, g), 6, 0, 8 + 8 * (int)f->param_count)
        || !skip_is(insn(im, g + 1), 0, 20, 6) || jump_to(im, g + 2) != w - 9) return 0;
    g += 3;
    for (j = 0; j < f->param_count; j++) {
      if (f->params[j] != IR_SCALAR_FLAG) continue;
      if (!imm_is(insn(im, g), 3, 3, 6, 21, 8 + (int)j * 8)
          || !imm_is(insn(im, g + 1), 19, 3, 6, 6, 2)
          || !skip_is(insn(im, g + 2), 1, 6, 0) || jump_to(im, g + 3) != w - 12) return 0;
      g += 4;
    }
    while (next < w - 15 && !plus_is(insn(im, next), 8, 2, 0)) next++;
    if (next == w - 15 || jump_to(im, g) != next) return 0;
    next++;
  }
  return i + 1 == im->words && jump_to(im, i) == w - 9;
}

static int valid_form(uint32_t w) {
  unsigned f = (w >> 12) & 7, top = w >> 25;
  switch (w & 127) {
    case 0x37: return 1;
    case 0x6f: return ((w >> 7) & 31) == 0;
    case 0x63: return f == 0 || f == 1 || f == 7;
    case 0x03: return f == 3 || f == 4 || f == 6;
    case 0x23: return f == 2 || f == 3;
    case 0x13: return f == 0 || f == 3 || f == 4 || f == 7 || (f == 1 && top < 2);
    case 0x1b: return f == 0 || (!top && (f == 1 || f == 5));
    case 0x3b: return !top && !f;
    case 0x33: return (!top && (f == 0 || f == 3 || f == 4 || f == 6 || f == 7))
      || (top == 32 && !f) || (top == 1 && (f == 0 || f == 3 || f == 5 || f == 7));
    case 0x73: return w == 0x73;
  }
  return 0;
}

static int guest_edges(const Image *im) {
  size_t i, calls = 0, end = site(im, 2);
  if (end < 15 || end == im->words || insn(im, im->start) == 0x73) return 0;
  for (i = 0; i < im->words; i++) {
    uint32_t w = insn(im, i);
    unsigned op = w & 127, rd = (w >> 7) & 31;
    if (!valid_form(w)) return 0;
    if (i < end - 15 && op != 35 && op != 99
        && (rd == 22 || rd == 21 || rd == 3 || rd == 4)) return 0;
    if (op == 111 || op == 99) {
      uint64_t dst = i * 4 + (op == 111 ? jump_delta(w) : branch_delta(w));
      if (dst % 4 || dst / 4 >= im->words || insn(im, (size_t)(dst / 4)) == 0x73)
        return 0;
    }
    if (op == 0x73) {
      int code = calls == 0 ? 2 : calls <= 8 ? 16 : calls <= 16 ? 26
        : calls == 17 ? 0 : calls == 18 ? 240 : 241;
      if (!i || !call_is(im, i - 1, code)) return 0;
      calls++;
    }
  }
  return calls == 20 && (insn(im, im->words - 1) & 4095) == 111;
}

static int reg_is(uint32_t w, unsigned op, unsigned f, unsigned rd, unsigned x, unsigned y) {
  return (w & 127) == op && ((w >> 12) & 7) == f && ((w >> 7) & 31) == rd
    && ((w >> 15) & 31) == x && (w >> 20) == y;
}

/* Four unsigned byte loads in order, with three shifts by eight. */
static int big_word(const Image *im, size_t i, unsigned rd, int off) {
  int b;
  if (!imm_is(insn(im, i++), 3, 4, rd, 3, off)) return 0;
  for (b = 1; b < 4; b++) {
    if (!imm_is(insn(im, i++), 19, 1, rd, rd, 8)
        || !imm_is(insn(im, i++), 3, 4, 7, 3, off + b)
        || !reg_is(insn(im, i++), 51, 6, rd, rd, 7)) return 0;
  }
  return 1;
}

static int sha_block(const Image *im) {
  unsigned off;
  size_t i = site(im, 2) + 2;
  for (off = 0; off < 24; off += 4, i += 11)
    if (!big_word(im, i, 6, (int)off) || !store_is(insn(im, i + 10), 2, 6, 3, 24 + off))
      return 0;
  if (insn(im, i++) != 0x80000337u || !store_is(insn(im, i++), 2, 6, 3, 48)) return 0;
  for (off = 52; off < 84; off += 4)
    if (!store_is(insn(im, i++), 2, 0, 3, off)) return 0;
  return plus_is(insn(im, i), 6, 0, 192) && store_is(insn(im, i + 1), 2, 6, 3, 84);
}

static int round_loops(const Image *im) {
  size_t i = site(im, 2) + 2 + 66 + 12, start, k;
  if (!plus_is(insn(im, i++), 13, 3, 88) || !plus_is(insn(im, i++), 14, 3, 280)) return 0;
  start = i;
  while (i < im->words && (insn(im, i) & 127) != 99) i++;
  if (i < start + 2 || !store_is(insn(im, i - 2), 2, 10, 13, 0)
      || !plus_is(insn(im, i - 1), 13, 13, 4) || (insn(im, i) & 0x1fff07f) != 0xe69063
      || i * 4 + branch_delta(insn(im, i)) != start * 4) return 0;
  i++;
  for (k = 0; k < 8; k++)
    if (!imm_is(insn(im, i++), 3, 6, 20 + (unsigned)k, 4, 256 + 4 * (int)k)) return 0;
  if (!plus_is(insn(im, i++), 13, 3, 24) || !plus_is(insn(im, i++), 14, 4, 0)
      || !plus_is(insn(im, i++), 15, 3, 280)) return 0;
  start = i;
  while (i < im->words && (insn(im, i) & 127) != 99) i++;
  return i >= start + 2 && plus_is(insn(im, i - 2), 13, 13, 4)
    && plus_is(insn(im, i - 1), 14, 14, 4) && (insn(im, i) & 0x1fff07f) == 0xf69063
    && i * 4 + branch_delta(insn(im, i)) == start * 4 && i + 15 == site(im, 16);
}

static int commit_words(const Image *im) {
  size_t i = site(im, 16);
  unsigned k;
  if (i < 14 || i == im->words) return 0;
  i -= 14;
  for (k = 0; k < 8; k++, i += 16) {
    if (!imm_is(insn(im, i), 3, 6, 6, 4, 256 + (int)k * 4)
        || !reg_is(insn(im, i + 1), 59, 0, 6, 6, 20 + k)
        || !store_is(insn(im, i + 2), 2, 6, 3, 24 + 4 * k)
        || !big_word(im, i + 3, 11, 24 + (int)k * 4)
        || !plus_is(insn(im, i + 13), 10, 0, (int)k) || !call_is(im, i + 14, 16)) return 0;
  }
  for (k = 0; k < 8; k++, i += 4)
    if (!plus_is(insn(im, i), 10, 0, (int)k) || !plus_is(insn(im, i + 1), 11, 0, 0)
        || !call_is(im, i + 2, 26)) return 0;
  return plus_is(insn(im, i), 10, 0, 0) && call_is(im, i + 1, 0)
    && jump_to(im, i + 3) == site(im, 2) - 9;
}

static int unchanged_on_error(const IrProgram *p, const char *code, const char *name, int prior) {
  FILE *fp = tmpfile();
  Diag d = {0};
  int ok;
  if (!fp) return 0;
  if (prior) diag_fail(&d, code, name, "first");
  ok = fputc(0x5a, fp) == 0x5a && rv_write_elf(p, fp, &d) == 1 && error_is(&d, code, name)
    && (!prior || !strcmp(d.msg, "first")) && !fseek(fp, 0, SEEK_SET)
    && fgetc(fp) == 0x5a && fgetc(fp) == EOF && !ferror(fp);
  return !fclose(fp) && ok;
}

static int invalid_image(void) {
  IrFunc fs[] = {simple(), simple()};
  IrProgram p = {fs, 0};
  if (!unchanged_on_error(&p, "REFUSE_LOWER", "-", 0)) return 0;
  p.func_count = 2;
  fs[1].name = "missing";
  fs[1].body.items = NULL;
  return unchanged_on_error(&p, "REFUSE_LOWER", "missing", 0)
    && unchanged_on_error(&p, "PRIOR", "previous", 1);
}

static size_t short_sink(const void *data, size_t width, size_t count, FILE *fp) {
  return count && width == 1 ? fwrite(data, width, count - 1, fp) : 0;
}

static int short_image(const IrProgram *p, size_t n) {
  FILE *fp = tmpfile();
  Diag d = {0};
  int ok;
  if (!fp) return 0;
  ok = rv_image_to(p, fp, &d, short_sink) == 2 && error_is(&d, "IO_WRITE", "-")
    && n && ftell(fp) == (long)n - 1;
  return !fclose(fp) && ok;
}

static int repeat_image(const IrProgram *p, const Image *a) {
  Image b = {0};
  int ok = capture_image(p, &b) && a->size == b.size && !memcmp(a->p, b.p, a->size);
  free(b.p);
  return ok;
}

static int single_image(void) {
  IrFunc f = simple();
  IrProgram p = {&f, 1};
  Image im = {0};
  int ok = capture_image(&p, &im) && layout(&im) && note_rows(&im, &p, 24)
    && guest_edges(&im) && dispatch_paths(&im, &p);
  free(im.p);
  return ok;
}

/* The largest descriptor fits. Seven SUBs per entry still fit in a
   scalar fragment, but exceed the total limit with all the Flag checks. */
static int maximum_image(void) {
  IrFunc fs[1024];
  char names[1024][256];
  IrScalar args[32];
  IrExpr sub[4];
  IrStmt ret = ret_one;
  const IrStmt *body[] = {&ret};
  IrProgram p = {fs, 1024};
  Image im = {0};
  RvText t = {0};
  Diag d = {0};
  unsigned i;
  int ok;
  for (i = 0; i < 32; i++) args[i] = IR_SCALAR_FLAG;
  for (i = 0; i < 1024; i++) {
    if (snprintf(names[i], 256, "_%0254u", i) != 255) return 0;
    fs[i] = simple();
    fs[i].name = names[i];
    fs[i].params = args;
    fs[i].local_count = fs[i].param_count = 32;
    fs[i].body.items = body;
  }
  ok = capture_image(&p, &im) && layout(&im) && note_rows(&im, &p, 307208)
    && dispatch_paths(&im, &p) && guest_edges(&im);
  free(im.p);
  sub[0] = zero;
  for (i = 1; i < 4; i++)
    sub[i] = (IrExpr){.kind = IR_EXPR_BINARY, .op = IR_OP_SUB,
                      .left = sub + i - 1, .right = sub + i - 1};
  ret.expr = &sub[3];
  ok = ok && !rv_write_text(&p, &t, &d) && !d.set && t.count < 262144;
  rv_text_free(&t);
  return ok && unchanged_on_error(&p, "RISCV_LIMIT", "-", 0);
}

static int load_image(const Case *c, Arena *a, IrProgram *p, Image *im) {
  Diag d = {0};
  Machine m;
  if (load_case(c, a, &m, &d) && !rv_lower_program(&m, p) && !d.set
      && p->func_count == c->count && c->inspect(p->funcs) && capture_image(p, im)) return 1;
  if (d.set) diag_print(&d, stderr);
  return 0;
}

static const Case kit_image = {
  .label = "kit-image", .file = "examples/entries.lang", .text = "",
  .mode = CHECK_KIT, .count = 3, .inspect = entries
};

static int check_images(void) {
  Arena a;
  IrProgram p = {0};
  Image im = {0};
  int ready;
  size_t i, j, passed = 0;
  const size_t ns = sizeof cases / sizeof cases[0];
  const size_t ni = sizeof instruction_cases / sizeof instruction_cases[0];
  arena_init(&a, (size_t)1 << 27);
  ready = load_image(&kit_image, &a, &p, &im);
  const struct { const char *label; int ok; } tests[] = {
    {"sha-empty", digest_is((const unsigned char *)"", 0,
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")},
    {"sha-abc", digest_is((const unsigned char *)"abc", 3,
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")},
    {"record-a", record_vector(0)}, {"record-b", record_vector(1)},
    {"record-c", record_vector(2)}, {"record-d", record_vector(3)},
    {"record-e", record_vector(4)},
    {"single-image", single_image()},
    {"maximum-image", maximum_image()},
    {"invalid-image", invalid_image()},
    {"load-layout", ready && layout(&im)},
    {"kit-note", ready && note_rows(&im, &p, 76)},
    {"guest-edges", ready && guest_edges(&im)},
    {"hint-dispatch", ready && dispatch_paths(&im, &p)},
    {"public-record", ready && public_record(&im)},
    {"public-write", ready && public_write(&im)},
    {"sha-block", ready && sha_block(&im)},
    {"sha-loops", ready && round_loops(&im)},
    {"commit-words", ready && commit_words(&im)},
    {"short-image", ready && short_image(&p, im.size)},
    {"repeat-image", ready && repeat_image(&p, &im)}
  };
  size_t n = sizeof tests / sizeof tests[0];
  free(im.p);
  arena_release(&a);
  if (n != 21) {
    fprintf(stderr, "FAIL rvcheck image count %zu\n", n);
    return 0;
  }
  for (i = 0; i < n; i++) {
    for (j = 0; j < ns + ni + i; j++) {
      const char *old = j < ns ? cases[j].label
        : j < ns + ni ? instruction_cases[j - ns].label : tests[j - ns - ni].label;
      if (!strcmp(tests[i].label, old)) {
        fprintf(stderr, "FAIL rvcheck duplicate %s\n", old);
        return 0;
      }
    }
    if (tests[i].ok) passed++;
    else fprintf(stderr, "FAIL rvcheck %s image\n", tests[i].label);
  }
  printf("rvcheck: %zu/%zu image checks passed\n", passed, n);
  return passed == n;
}

/* Keep the fixture inventory independent of the reader. Each label names
   one new file. The gate compares the whole report with expect.txt. */
static int fixture_part(const char *dir, const char *label, const char *suffix,
                        const void *p, size_t size) {
  char path[4096];
  int fd, ok;
  int n = snprintf(path, sizeof path, "%s/%s.%s", dir, label, suffix);
  if (!*dir || n < 0 || (size_t)n >= sizeof path || size > 1360189) return 0;
  fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) return 0;
  ok = write(fd, p, size) == (ssize_t)size;
  if (close(fd)) ok = 0;
  if (!ok) unlink(path);
  return ok;
}

static int fixture_file(const char *dir, const char *label, const unsigned char *p,
                        size_t size, const char *code) {
  int ok = fixture_part(dir, label, "elf", p, size);
  if (ok && code)
    ok = printf("%s --check %d %s\n", label, strcmp(code, "OK") != 0, code) > 0;
  return ok;
}

/* Start at word 2 so the first word can test a missing predecessor in
   isolation. Word 1 is unreachable. Word 14 branches to 15 and 15 jumps to 16. */
static void form_text(Image *im) {
  static const uint32_t words[] = {
    0x0080006f, 0x00000013,
    0x0f000293, 0x73, 0x0f100293, 0x73, 0x00200293, 0x73,
    0x01000293, 0x73, 0x01a00293, 0x73, 0x00000293, 0x73,
    0x00000263, 0x0040006f,
    /* LUI, BNE and BGEU. Exercise zero, sign and high immediate bits. */
    0x00000037, 0x7ffff037, 0x80000037, 0xfffff037, 0x00001063, 0xfe007ee3,
    /* LD, LBU, LWU, SW and SD with both endpoints of the signed field. */
    0x80003003, 0x7ff03003, 0x80004003, 0x7ff04003, 0x80006003, 0x7ff06003,
    0x80002023, 0x7e002fa3, 0x80003023, 0x7e003fa3,
    /* ADDI, SLTIU, XORI, ANDI, SLLI and the word forms. */
    0x80000013, 0x7ff00013, 0x80003013, 0x7ff03013, 0x80004013, 0x7ff04013,
    0x80007013, 0x7ff07013, 0x00001013, 0x01f01013, 0x02001013, 0x03f01013,
    0x8000001b, 0x7ff0001b, 0x0000101b, 0x01f0101b, 0x0000501b, 0x01f0501b,
    /* ADDW, ADD, SLTU, XOR, OR, AND, SUB, MUL, MULHU, DIVU and REMU. */
    0x0000003b, 0x00000033, 0x00003033, 0x00004033, 0x00006033, 0x00007033,
    0x40000033, 0x02000033, 0x02003033, 0x02005033, 0x02007033
  };
  size_t i;
  im->start = 2;
  rv_put64(im->p + 24, 0x78001008);
  for (i = 0; i < im->words; i++)
    rv_put32(im->p + 4096 + 4 * i, i < sizeof words / sizeof words[0] ? words[i] : 0x13);
  rv_put32(im->p + 4096 + 4 * (im->words - 1), 0x6f);
}

/* Use the two extreme aligned J displacements and both ends of the
   aligned B range. Fill the largest possible descriptor and file. */
static int limit_fixture(Image *big, const Image *kit) {
  size_t i;
  unsigned char *n;
  big->words = 262144;
  big->ro = 4096 + 4 * big->words;
  big->size = big->ro + 288 + 20 + 307208;
  big->p = calloc(big->size + 1, 1);
  if (!big->p) return 0;
  memcpy(big->p, kit->p, 4096);
  memcpy(big->p + big->ro, kit->p + kit->ro, 288 + 28);
  rv_put64(big->p + 96, 1048576);
  rv_put64(big->p + 104, 1048576);
  rv_put64(big->p + 128, big->ro);
  rv_put64(big->p + 136, 0x78000000 + big->ro);
  rv_put64(big->p + 144, 0x78000000 + big->ro);
  rv_put64(big->p + 192, 0x78001000 + big->ro);
  rv_put64(big->p + 200, 0x78001000 + big->ro);
  rv_put64(big->p + 240, big->ro + 288);
  rv_put64(big->p + 264, 307228);
  rv_put64(big->p + 272, 307228);
  form_text(big);
  rv_put32(big->p + 4096, 0x7fdff06f);
  rv_put32(big->p + big->ro - 4, 0x8040006f);
  rv_put32(big->p + 4100, 0x7e000ee3);
  rv_put32(big->p + 8192, 0x80000063);
  n = big->p + big->ro + 288;
  rv_put32(n + 4, 307208);
  rv_put32(n + 24, 1024);
  for (i = 0; i < 1024; i++) {
    unsigned char *row = n + 28 + 300 * i;
    rv_put32(row, 255);
    memset(row + 4, 'a', 255);
    if (snprintf((char *)row + 4 + 249, 7, "_'%04u", (unsigned)i) != 6) return 0;
    rv_put32(row + 260, 32);
    row[299] = 1;
  }
  return big->size == 1360188 && layout(big);
}

/* A pair changes one property in both copies of a field. A swap changes
   only header order. All other edits change one little-endian field. */
typedef struct {
  const char *label;
  size_t offset;
  unsigned width;
  uint64_t before, after;
} FixtureEdit;

enum { FIELD_PAIR = 16, HEADER_SWAP = 56 };

static const FixtureEdit elf_edits[] = {
  {"magic", 0, 1, 127, 0},
  {"class", 4, 1, 2, 1},
  {"endian", 5, 1, 1, 2},
  {"ident-version", 6, 1, 1, 0},
  {"abi", 7, 1, 0, 1},
  {"ident-pad", 15, 1, 0, 1},
  {"type", 16, 2, 2, 3},
  {"machine", 18, 2, 243, 62},
  {"elf-version", 20, 4, 1, 0},
  {"phoff", 32, 8, 64, UINT64_MAX},
  {"shoff", 40, 8, 0, 288},
  {"flags", 48, 4, 0, 1},
  {"ehsize", 52, 2, 64, 52},
  {"phentsize", 54, 2, 56, 32},
  {"phnum", 56, 2, 4, 3},
  {"shentsize", 58, 2, 0, 64},
  {"shnum", 60, 2, 0, 1},
  {"shstrndx", 62, 2, 0, 1},
  {"header-gap", 4095, 1, 0, 1},
  {"text-gap", 5856, 1, 0, 1},
  {"entry-low", 24, 8, 0x7800166c, 0x78000ffc},
  {"entry-end", 24, 8, 0x7800166c, 0x780016e0},
  {"entry-align", 24, 8, 0x7800166c, 0x78001002},
  {"header-order", 176, HEADER_SWAP, 1, 4},
  {"unsorted-loads", 64, HEADER_SWAP, 5, 4},
  {"text-type", 64, 4, 1, 3},
  {"text-permission", 68, 4, 5, 7},
  {"text-offset", 72, 8, 4096, 4100},
  {"text-start", 80, FIELD_PAIR, 0x78001000, 0x78000000},
  {"text-physical", 88, 8, 0x78001000, 0},
  {"text-empty", 96, FIELD_PAIR, 1760, 0},
  {"text-partial", 96, FIELD_PAIR, 1760, 1759},
  {"text-excess", 96, FIELD_PAIR, 1760, 1048580},
  {"text-tail", 104, 8, 1760, 1764},
  {"text-align", 112, 8, 4096, 4},
  {"ro-type", 120, 4, 1, 4},
  {"ro-permission", 124, 4, 4, 6},
  {"ro-offset", 128, 8, 8192, UINT64_MAX},
  {"overlap", 136, FIELD_PAIR, 0x78002000, 0x78001000},
  {"ro-physical", 144, 8, 0x78002000, 0},
  {"ro-size", 152, FIELD_PAIR, 288, 284},
  {"file-over-memory", 160, 8, 288, 287},
  {"ro-align", 168, 8, 4096, 8},
  {"round-table", 8192, 4, 0x428a2f98, 0x428a2f99},
  {"initial-table", 8448, 4, 0x6a09e667, 0x6a09e666},
  {"bss-type", 176, 4, 1, 0},
  {"bss-permission", 180, 4, 6, 4},
  {"bss-offset", 184, 8, 0, 4096},
  {"stack", 192, FIELD_PAIR, 0x78003000, 0x77fff000},
  {"bss-physical", 200, 8, 0x78003000, 0},
  {"bss-file", 208, 8, 0, 8},
  {"bss-size", 216, 8, 280, 272},
  {"bss-align", 224, 8, 4096, 0},
  {"endpoint", 216, 8, 280, UINT64_MAX},
  {"hint-page", 216, 8, 280, 4104},
  {"note-segment", 232, 4, 4, 1},
  {"note-permission", 236, 4, 4, 5},
  {"note-offset", 240, 8, 8480, 8484},
  {"note-address", 248, 8, 0, 4096},
  {"note-physical", 256, 8, 0, 4096},
  {"note-size", 264, 8, 96, 92},
  {"note-memory", 272, 8, 96, 100},
  {"note-align", 280, 8, 4, 8},
  {"owner-size", 8480, 4, 8, 7},
  {"owner", 8492, 1, 'T', 't'},
  {"owner-nul", 8499, 1, 0, 'X'},
  {"note-type", 8488, 4, 1, 2},
  {"version", 8500, 4, 1, 2},
  {"descriptor-short", 8484, 4, 76, 72},
  {"descriptor-long", 8484, 4, 76, 80},
  {"descriptor-wrap", 8484, 4, 76, UINT32_MAX},
  {"count-zero", 8504, 4, 3, 0},
  {"count-excess", 8504, 4, 3, 1025},
  {"row-short", 8504, 4, 3, 4},
  {"row-extra", 8504, 4, 3, 2},
  {"name-empty", 8508, 4, 8, 0},
  {"name-excess", 8508, 4, 8, 256},
  {"name-incomplete", 8556, 4, 4, 16},
  {"name-first", 8512, 1, 'd', '1'},
  {"name-later", 8513, 1, 'i', '-'},
  {"name-byte", 8514, 1, 's', 0xff},
  {"name-nul", 8515, 1, 'c', 0},
  {"name-pad", 8543, 1, 0, 1}
};

/* Name 0010 now matches the nonadjacent name 0000. */
static const FixtureEdit duplicate_name = {
  "duplicate", 1052672 + 288 + 28 + 10 * 300 + 257, 1, '1', '0'
};

static const FixtureEdit tag_edits[] = {
  {"arity", 8520, 4, 2, 33},
  {"arity-incomplete", 8564, 4, 3, 5},
  {"result-tag", 8568, 4, 0, 2},
  {"argument-tag", 8574, 1, 0, 2},
  {"argument-pad", 8575, 1, 0, 1}
};

#define WORD_EDIT(label, i, old, value) {label, 4096 + 4 * (i), 4, old, value}
static const FixtureEdit opcode_edits[] = {
  WORD_EDIT("compressed", 0, 0x0080006f, 0x00010001),
  WORD_EDIT("unreachable", 1, 0x13, 0xffffffff),
  WORD_EDIT("branch-f3", 1, 0x13, 0x2063),
  WORD_EDIT("bltu", 1, 0x13, 0x6063),
  WORD_EDIT("load-f3", 1, 0x13, 0x7003),
  WORD_EDIT("store-f3", 1, 0x13, 0x4023),
  WORD_EDIT("immediate-f3", 1, 0x13, 0x2013),
  WORD_EDIT("register-f3", 1, 0x13, 0x2033),
  WORD_EDIT("register-f7", 1, 0x13, 0x04000033),
  WORD_EDIT("sub-f3", 1, 0x13, 0x40004033),
  WORD_EDIT("mul-f3", 1, 0x13, 0x02001033),
  WORD_EDIT("reserved-shift", 1, 0x13, 0x04001013),
  WORD_EDIT("slliw-wide", 1, 0x13, 0x0200101b),
  WORD_EDIT("srliw-wide", 1, 0x13, 0x0200501b),
  WORD_EDIT("word-f3", 1, 0x13, 0x103b),
  WORD_EDIT("word-f7", 1, 0x13, 0x4000003b),
  WORD_EDIT("jalr", 1, 0x13, 0x67),
  WORD_EDIT("jal-link", 1, 0x13, 0xef),
  WORD_EDIT("ebreak", 1, 0x13, 0x00100073),
  WORD_EDIT("csr", 1, 0x13, 0x1073),
  WORD_EDIT("system", 1, 0x13, 0xf3),
  WORD_EDIT("branch-align", 14, 0x263, 0x163),
  WORD_EDIT("branch-low", 0, 0x0080006f, 0xfe000ee3),
  WORD_EDIT("branch-end", 14, 0x263, 0x6a000463),
  WORD_EDIT("jump-align", 0, 0x0080006f, 0x0020006f),
  WORD_EDIT("jump-low", 0, 0x0080006f, 0xffdff06f),
  WORD_EDIT("jump-end", 0, 0x0080006f, 0x6e00006f)
};

static const FixtureEdit limit_edits[] = {
  WORD_EDIT("jump-min", 262143, 0x8040006f, 0x8000006f),
  WORD_EDIT("jump-max", 0, 0x7fdff06f, 0x7ffff06f),
  WORD_EDIT("branch-max", 1, 0x7e000ee3, 0x7e000fe3)
};

static const FixtureEdit end_edits[] = {
  WORD_EDIT("fall-through", 439, 0x6f, 0x13),
  WORD_EDIT("final-branch", 439, 0x6f, 0x63)
};

static const FixtureEdit last_call = WORD_EDIT("final-return", 438, 0x293, 0x00200293);

static const FixtureEdit call_edits[] = {
  WORD_EDIT("no-predecessor", 0, 0x0080006f, 0x73),
  WORD_EDIT("wrong-rd", 2, 0x0f000293, 0x0f000313),
  WORD_EDIT("wrong-rs1", 2, 0x0f000293, 0x0f008293),
  WORD_EDIT("wrong-operation", 2, 0x0f000293, 0x0f004293),
  WORD_EDIT("unknown-code", 2, 0x0f000293, 0x0f200293),
  {"entry-ecall", 24, 8, 0x78001008, 0x7800100c},
  WORD_EDIT("branch-ecall", 14, 0x263, 0xfe000ee3),
  WORD_EDIT("jump-ecall", 15, 0x0040006f, 0xff9ff06f),
  WORD_EDIT("missing-len", 3, 0x73, 0x13),
  WORD_EDIT("missing-read", 5, 0x73, 0x13),
  WORD_EDIT("missing-write", 7, 0x73, 0x13),
  WORD_EDIT("missing-commit", 9, 0x73, 0x13),
  WORD_EDIT("missing-deferred", 11, 0x73, 0x13),
  WORD_EDIT("missing-halt", 13, 0x73, 0x13)
};
#undef WORD_EDIT

static int edit_case(const char *dir, Image *im, const FixtureEdit *e, const char *code) {
  unsigned char saved[112], *p;
  size_t i, span = e->width == HEADER_SWAP ? 112 : e->width;
  int ok;
  if (e->offset > im->size || span > im->size - e->offset || span > sizeof saved
      || e->before == e->after) return 0;
  p = im->p + e->offset;
  memcpy(saved, p, span);
  if (e->width == HEADER_SWAP) {
    /* The complete headers have passed layout(). Check the selected pair. */
    size_t key = e->offset == 64 ? 4 : 0;
    if (le32(p + key) != e->before || le32(p + key + 56) != e->after) return 0;
    memcpy(p, saved + 56, 56);
    memcpy(p + 56, saved, 56);
  } else {
    if (span != 1 && span != 2 && span != 4 && span != 8 && span != FIELD_PAIR) return 0;
    for (i = 0; i < span; i++)
      if (p[i] != (unsigned char)(e->before >> (8 * (i % 8)))) return 0;
    for (i = 0; i < span; i++) p[i] = (unsigned char)(e->after >> (8 * (i % 8)));
  }
  ok = memcmp(saved, p, span) && fixture_file(dir, e->label, im->p, im->size, code);
  memcpy(p, saved, span);
  return ok;
}

static int edit_group(const char *dir, Image *im, const FixtureEdit *list,
                      size_t count, const char *code) {
  size_t i;
  for (i = 0; i < count; i++) {
    if (!edit_case(dir, im, list + i, code)) {
      fprintf(stderr, "rvcheck: cannot make case %s\n", list[i].label);
      return 0;
    }
  }
  return 1;
}

static int one_entry(const char *dir, const Image *kit) {
  unsigned char buf[8480 + 44];
  Image one = *kit;
  one.p = buf;
  one.size = sizeof buf;
  memcpy(buf, kit->p, 8480 + 28);
  rv_put64(buf + 264, 44);
  rv_put64(buf + 272, 44);
  rv_put32(buf + 8484, 24);
  rv_put32(buf + 8504, 1);
  rv_put32(buf + 8508, 1);
  rv_put32(buf + 8512, '_');
  rv_put64(buf + 8516, 0);
  return layout(&one) && fixture_file(dir, "one", buf, sizeof buf, "OK");
}

#define EDIT_COUNT(list) (sizeof list / sizeof list[0])

/* Keep the input as bytes. The empty vector and no vector are distinct.
   An input can include a NUL. The answer includes only completed lines. */
typedef struct {
  const char *name, *mode, *code, *input, *answer;
  size_t length;
} Trial;

#define LINE(name, code, input, answer) {name, "--run", code, input, answer, sizeof(input) - 1}
#define HEX(name, code, input, answer) {name, "--raw-hint", code, input, answer, sizeof(input) - 1}
#define CALL_A "discount 3 5\n"
#define CALL_C "pick 2 4 9\n"
#define CALL_E "pick 1 72623859790382856 9\n"
#define BAD_CALL "status 2\n"
#define ARGS31 " 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24 25 26 27 28 29 30 31"

static int submit_trial(const char *dir, const Image *im, const Trial *t) {
  int status = !strcmp(t->code, "OK") ? 0 : !strcmp(t->code, "USAGE") ? 2 : 1;
  size_t n = strlen(t->answer);
  return t->length <= 8194 && n <= 1024
    && fixture_file(dir, t->name, im->p, im->size, NULL)
    && fixture_part(dir, t->name, "in", t->input, t->length)
    && fixture_part(dir, t->name, "out", t->answer, n)
    && printf("%s %s %d %s\n", t->name, t->mode, status, t->code) > 0;
}

static int trials(const char *dir, const Image *im, const Trial *list, size_t n) {
  size_t i;
  for (i = 0; i < n; i++)
    if (!submit_trial(dir, im, list + i)) return 0;
  return 1;
}

static int host_trials(const char *dir, const Image *kit) {
  char line[1026], raw[8194];
  const Trial rows[] = {
    LINE("reset", "OK", CALL_A CALL_C CALL_E CALL_A, "0\nRefused\n72623859790382856\n0\n"),
    LINE("flag-arms", "OK", "pick 0 4 9\npick 1 4 9\npick 18446744073709551615 4 9\n",
         "9\n4\nRefused\n"),
    LINE("unsigned", "OK", "discount 18446744073709551615 0\ncheap 18446744073709551615\n"
         "discount 0 18446744073709551615\ncheap 100\n", "18446744073709551615\n0\n0\n1\n"),
    LINE("no-final-lf", "OK", "cheap 001", "1\n"),
    {"line-limit", "--run", "OK", line, "1\n", 1024},
    LINE("short-dirty", "OK", "pick 2 4\n", BAD_CALL),
    LINE("too-few", "OK", "cheap\n", BAD_CALL),
    LINE("too-many", "OK", "discount 3 5 6\n", BAD_CALL),
    HEX("raw-empty", "OK", "", BAD_CALL),
    HEX("raw-one", "OK", "01", BAD_CALL),
    HEX("raw-seven", "OK", "01020304050607", BAD_CALL),
    HEX("raw-nine", "OK", "010203040506070809", BAD_CALL),
    {"raw-264", "--raw-hint", "OK", raw, BAD_CALL, 528},
    {"raw-272", "--raw-hint", "OK", raw, BAD_CALL, 544},
    {"raw-4096", "--raw-hint", "OK", raw, BAD_CALL, 8192},
    HEX("raw-index-max", "OK", "fFfFfFfFfFfFfFfF", BAD_CALL),
    HEX("raw-index-count", "OK", "0300000000000000", BAD_CALL),
    HEX("raw-short", "OK", "02000000000000000200000000000000", BAD_CALL),
    HEX("raw-long", "OK", "010000000000000000000000000000000000000000000000", BAD_CALL),
    HEX("raw-dirty", "OK", "0200000000000000020000000000000004000000000000000900000000000000",
        "Refused\n"),
    HEX("raw-E", "OK", "0200000000000000010000000000000008070605040302010900000000000000",
        "72623859790382856\n"),
    LINE("no-lines", "USAGE", "", ""),
    LINE("empty-line", "USAGE", "\n", ""),
    LINE("unknown-name", "USAGE", "price 2\n", ""),
    LINE("bad-name", "USAGE", "1pick 2 3 4\n", ""),
    LINE("plus", "USAGE", "cheap +1\n", ""),
    LINE("minus", "USAGE", "cheap -1\n", ""),
    LINE("overflow", "USAGE", "cheap 18446744073709551616\n", ""),
    LINE("dirty-neighbor", "USAGE", "pick 2 4 9q\n", ""),
    LINE("embedded-nul", "USAGE", "cheap 1\0x\n", ""),
    LINE("non-ascii", "USAGE", "cheap \xff\n", ""),
    LINE("leading-space", "USAGE", " cheap 1\n", ""),
    LINE("trailing-space", "USAGE", "cheap 1 \n", ""),
    LINE("double-space", "USAGE", "discount 3  5\n", ""),
    LINE("tab", "USAGE", "cheap\t1\n", ""),
    LINE("crlf", "USAGE", "cheap 1\r\n", ""),
    {"long-line", "--run", "USAGE", line, "", 1026},
    LINE("extra-argument", "USAGE", "pick 1" ARGS31 " 32 33\n", ""),
    LINE("partial-batch", "USAGE", CALL_A "cheap x\n" CALL_E, "0\n"),
    HEX("odd-hex", "USAGE", "abc", ""),
    HEX("bad-hex", "USAGE", "0z", ""),
    {"raw-4097", "--raw-hint", "USAGE", raw, "", sizeof raw}
  };
  memset(raw, '0', sizeof raw);
  memset(line, '0', sizeof line);
  memcpy(line, "cheap ", 6);
  line[1025] = '\n';
  return trials(dir, kit, rows, EDIT_COUNT(rows));
}

static const Case *grid_case(const char *label) {
  size_t i;
  for (i = 0; i < EDIT_COUNT(cases); i++)
    if (!strcmp(label, cases[i].label)) return cases + i;
  return NULL;
}

static int grid_trials(const char *dir, const char *label, const Trial *list, size_t n) {
  const Case *c = grid_case(label);
  Arena a;
  IrProgram p = {0};
  Image im = {0};
  int ok;
  if (!c) return 0;
  arena_init(&a, (size_t)1 << 27);
  ok = load_image(c, &a, &p, &im) && layout(&im) && guest_edges(&im)
    && dispatch_paths(&im, &p) && trials(dir, &im, list, n);
  free(im.p);
  arena_release(&a);
  return ok;
}

static int arithmetic_trials(const char *dir) {
  static const Trial fit[] = {
    HEX("zero-arity", "OK", "0000000000000000", "18446744073709551615\n"),
    LINE("add-carry", "OK", "addOr 18446744073709551615 1\naddSeen 18446744073709551615 1\n"
         "addOr 9223372036854775808 1\n", "7\n0\n9223372036854775809\n"),
    LINE("high-product", "OK", "mulOr 4294967295 4294967297\nmulSeen 4294967296 4294967296\n"
         "mulOr 18446744073709551615 2\n", "18446744073709551615\n0\n7\n"),
    LINE("cross-carry", "OK", "mulOr 4294967295 4294967298\nmulSeen 4294967295 4294967298\n",
         "7\n0\n")
  };
  char hint[528];
  const Trial scalar[] = {
    LINE("division", "OK", "divOr 9 2\nremOr 9 2\ndivOr 9 0\nremOr 9 0\n"
         "divOr 18446744073709551615 2\nremOr 18446744073709551615 2\n",
         "4\n1\n7\n7\n9223372036854775807\n1\n"),
    LINE("arity-32", "OK", "pick32 1" ARGS31 "\npick32 0" ARGS31 "\n", "1\n31\n"),
    LINE("arity-33", "OK", "pick32 1" ARGS31 " 32\n", BAD_CALL),
    {"raw-arity-32", "--raw-hint", "OK", hint, "255\n", sizeof hint}
  };
  memset(hint, '0', sizeof hint);
  hint[1] = '3';
  hint[512] = 'F';
  hint[513] = 'f';
  return grid_trials(dir, "fits-grid", fit, EDIT_COUNT(fit))
    && grid_trials(dir, "scalar-grid", scalar, EDIT_COUNT(scalar));
}

static int invalid_runs(const char *dir, const Image *kit) {
  static const Trial rows[] = {
    LINE("run-elf", "RV_ELF", CALL_A, ""),
    {"absent-elf", "--no-hint", "RV_ELF", "", "", 0},
    HEX("raw-elf", "RV_ELF", "xy", "")
  };
  static const Trial bad_word = LINE("run-opcode", "RV_OPCODE", "cheap 1\n", "");
  Image im = *kit;
  unsigned char buf[8576];
  if (kit->size != sizeof buf || kit->p[0] != 127 || !plus_is(insn(kit, 0), 8, 2, 0))
    return 0;
  im.p = memcpy(buf, kit->p, sizeof buf);
  buf[0] = 0;
  if (!trials(dir, &im, rows, EDIT_COUNT(rows))) return 0;
  buf[0] = 127;
  rv_put32(buf + 4096, 0x00100073u);
  return submit_trial(dir, &im, &bad_word);
}

/* Use the space after the checked text for short test sequences. Redirect
   one verified instruction, execute that instruction, then run the probe.
   Never transfer directly to ECALL. The original image stays intact. */
static void begin_trial(RvAsm *a, const Image *im) {
  size_t i;
  for (i = 0; i < im->words && !a->diag->set; i++) rv_emit(a, insn(im, i));
}

static int redirect_before(RvAsm *a, const Image *im, size_t at) {
  uint32_t old = insn(im, at);
  if (!old || old == 0x73 || (old & 127) == 99 || (old & 127) == 111
      || insn(im, at + 1) == 0x73 || a->diag->set || at >= a->len
      || a->words[at] != old) return 0;
  a->words[at] = rv_j_word(a, ((int32_t)a->len - (int32_t)at) * 4);
  return !a->diag->set;
}

static int redirect(RvAsm *a, const Image *im, size_t at) {
  if (!redirect_before(a, im, at)) return 0;
  rv_emit(a, insn(im, at));
  return !a->diag->set;
}

static void resume_at(RvAsm *a, size_t target) {
  rv_emit(a, rv_j_word(a, ((int32_t)target - (int32_t)a->len) * 4));
}

static int save_trial(const char *dir, const Image *kit, const RvAsm *a, const Trial *t) {
  Image im = *kit;
  unsigned char buf[8576];
  size_t i;
  if (a->diag->set || kit->size != sizeof buf || kit->ro != 8192
      || a->len <= kit->words || a->len > 1024) return 0;
  im.p = memcpy(buf, kit->p, sizeof buf);
  im.words = a->len;
  rv_put64(buf + 96, 4 * a->len);
  rv_put64(buf + 104, 4 * a->len);
  for (i = 0; i < a->len; i++) rv_put32(buf + 4096 + i * 4, a->words[i]);
  return layout(&im) && submit_trial(dir, &im, t);
}

/* A mismatch causes RV_MEM instead of a normal return. Use the literal
   record and digest pins to check guest values before the actual calls. */
static void equal_regs(RvAsm *a, unsigned x, unsigned y) {
  rv_emit(a, rv_b_word(a, 0, x, y, 8));
  rv_ld(a, 6, 0, 0);
}

static void equal_word(RvAsm *a, unsigned x, uint64_t value) {
  rv_li(a, 31, value);
  equal_regs(a, x, 31);
}

static int pin_calls(RvAsm *a, const Image *im, unsigned row) {
  unsigned char record[24], hash[32];
  size_t w = site(im, 2), c = site(im, 16), i;
  if (!vector_bytes(row, record, hash) || !redirect(a, im, w - 1)) return 0;
  for (i = 0; i < 3; i++) {
    rv_ld(a, 30, 3, (int32_t)i * 8);
    equal_word(a, 30, le64(record + i * 8));
  }
  resume_at(a, w);
  for (i = 0; i < 8; i++, c += 16) {
    if (!redirect(a, im, c - 1)) return 0;
    equal_word(a, 11, le32(hash + i * 4));
    resume_at(a, c);
  }
  return !a->diag->set;
}

static int pinned_trials(const char *dir, const Image *im) {
  static const Trial rows[] = {
    LINE("A", "OK", CALL_A, "0\n"),
    LINE("B", "OK", "cheap 101\n", "0\n"),
    LINE("C", "OK", CALL_C, "Refused\n"),
    {"D", "--no-hint", "OK", "", BAD_CALL, 0},
    LINE("E", "OK", CALL_E, "72623859790382856\n")
  };
  unsigned i;
  for (i = 0; i < EDIT_COUNT(rows); i++) {
    Diag d = {0};
    RvAsm a = {.diag = &d, .name = rows[i].name};
    int ok;
    begin_trial(&a, im);
    ok = pin_calls(&a, im, i) && save_trial(dir, im, &a, rows + i);
    free(a.words);
    if (!ok) return 0;
  }
  return 1;
}

/* Compare the CLI file to the checked image before using the image for
   the five instrumented runs. The CLI file cannot set a read bound. */
static int same_grid_file(const char *dir, const char *name, const Image *im) {
  char path[4096];
  unsigned char block[4096];
  size_t pos = 0;
  int n = snprintf(path, sizeof path, "%s/cli-%s.elf", dir, name);
  FILE *fp;
  int ok;
  if (n < 0 || (size_t)n >= sizeof path) return 0;
  fp = fopen(path, "rb");
  if (!fp) return 0;
  while (pos < im->size) {
    size_t count = im->size - pos;
    if (count > sizeof block) count = sizeof block;
    if (fread(block, 1, count, fp) != count || memcmp(im->p + pos, block, count)) break;
    pos += count;
  }
  ok = pos == im->size && fgetc(fp) == EOF && !ferror(fp);
  return !fclose(fp) && ok;
}

static int check_grid(const char *dir) {
  const struct {
    const Case *source;
    const char *file, *label;
    size_t descriptor;
  } modules[] = {
    {&kit_image, "entries", "entries", 76},
    {grid_case("fits-grid"), "fits", "fits", 212},
    {grid_case("scalar-grid"), "mixed", "probe", 132}
  };
  Image images[EDIT_COUNT(modules)] = {{0}};
  size_t i;
  int ok = 1;
  if (!*dir) return 2;
  for (i = 0; ok && i < EDIT_COUNT(modules); i++) {
    Arena a;
    IrProgram p = {0};
    Image *im = &images[i];
    arena_init(&a, (size_t)1 << 27);
    ok = modules[i].source && load_image(modules[i].source, &a, &p, im)
      && same_grid_file(dir, modules[i].file, im) && layout(im)
      && note_rows(im, &p, modules[i].descriptor) && guest_edges(im)
      && dispatch_paths(im, &p)
      && printf("%s %zu\n", modules[i].label, (size_t)p.func_count) > 0;
    arena_release(&a);
    if (!ok) fprintf(stderr, "rvcheck: grid image %s\n", modules[i].label);
  }
  if (ok && (!pinned_trials(dir, &images[0]) || fflush(stdout))) {
    fprintf(stderr, "rvcheck: grid public fixtures\n");
    ok = 0;
  }
  for (i = 0; i < EDIT_COUNT(modules); i++) free(images[i].p);
  return ok ? 0 : 1;
}

static void word_ops(RvAsm *a) {
  rv_addi(a, 0, 0, -1);
  equal_word(a, 0, 0);
  rv_addi(a, 28, 0, -1);
  rv_i(a, 0x13, 1, 28, 28, 31);
  rv_emit(a, 0x80000eb7u); /* LUI x29,0x80000 */
  equal_regs(a, 29, 28);
  rv_addi(a, 30, 0, 1);
  rv_i(a, 0x1b, 1, 29, 30, 31);
  equal_regs(a, 29, 28);
  rv_i(a, 0x1b, 5, 29, 28, 0);
  equal_regs(a, 29, 28);
  rv_i(a, 0x1b, 5, 29, 28, 31);
  equal_regs(a, 29, 30);
  rv_addi(a, 29, 28, -1);
  rv_i(a, 0x1b, 0, 29, 29, 0);
  equal_word(a, 29, 2147483647);
  rv_addw(a, 29, 29, 30);
  equal_regs(a, 29, 28);
  rv_i(a, 0x13, 1, 29, 30, 63);
  rv_i(a, 0x1b, 0, 29, 29, -1);
  equal_word(a, 29, UINT64_MAX);
}

static void zero_divisor(RvAsm *a) {
  rv_li(a, 28, UINT64_C(0x8000000000000001));
  rv_reg(a, 1, 5, 29, 28, 0);
  equal_word(a, 29, UINT64_MAX);
  rv_reg(a, 1, 7, 29, 28, 0);
  equal_regs(a, 29, 28);
}

static void branch_offsets(RvAsm *a) {
  rv_addi(a, 28, 0, 2);
  rv_addi(a, 28, 28, -1);
  rv_emit(a, rv_b_word(a, 1, 28, 0, -4));
  equal_regs(a, 28, 0);
  rv_addi(a, 29, 0, -1);
  rv_emit(a, rv_b_word(a, 7, 29, 0, 12));
  rv_ld(a, 6, 0, 0);
  rv_ld(a, 6, 0, 0);
  rv_emit(a, rv_b_word(a, 7, 0, 29, -4));
  rv_emit(a, rv_j_word(a, 8));
  rv_ld(a, 6, 0, 0);
}

/* The first call has 24 hint bytes and one padded word. The last
   instruction in this image is the return jump after the two byte loads. */
static void endpoints(RvAsm *a) {
  rv_li(a, 28, 0x77f00000);
  rv_addi(a, 29, 0, -1);
  rv_sd(a, 29, 28, 0);
  rv_ld(a, 30, 28, 0);
  equal_regs(a, 30, 29);
  rv_sd(a, 29, 2, -8);
  rv_ld(a, 30, 2, -8);
  equal_regs(a, 30, 29);
  rv_sw(a, 29, 3, 0);
  rv_sw(a, 29, 3, 276);
  rv_lwu(a, 30, 3, 276);
  equal_word(a, 30, UINT32_MAX);
  rv_lwu(a, 30, 4, 0);
  equal_word(a, 30, 0x428a2f98);
  rv_i(a, 3, 4, 30, 4, 287);
  equal_word(a, 30, 0x5b);
  rv_ld(a, 30, 21, 0);
  equal_regs(a, 30, 0);
  rv_ld(a, 30, 21, 24);
  equal_regs(a, 30, 0);
  rv_i(a, 3, 4, 30, 21, 31);
  rv_li(a, 28, 0x78001000);
  rv_i(a, 3, 4, 30, 28, 0);
  rv_i(a, 3, 4, 30, 28, ((int32_t)a->len + 2) * 4 - 1);
}

static void fresh_state(RvAsm *a) {
  equal_regs(a, 2, 0);
  equal_regs(a, 3, 0);
  equal_regs(a, 4, 0);
  equal_regs(a, 21, 0);
  equal_regs(a, 29, 0);
  rv_li(a, 28, 0x77f00000);
  rv_ld(a, 30, 28, 0);
  equal_regs(a, 30, 0);
  rv_addi(a, 29, 0, 1);
  rv_sd(a, 29, 28, 0);
  rv_li(a, 28, 0x78003000);
  rv_ld(a, 30, 28, 272);
  equal_regs(a, 30, 0);
  rv_sd(a, 29, 28, 272);
}

typedef enum {
  READ_FIRST, LENGTH_TWICE, BAD_LENGTH, HINT_BASE, HINT_ALIGN, READ_TWICE, SKIP_READ,
  FORCE_READ, BAD_FD, WRITE_TWICE, EARLY_COMMIT, LATE_LEN, SKIP_WRITE,
  LOAD_ZERO, LOAD_HIGH, LOAD_ALIGN, STORE_ALIGN, STORE_RX, STORE_RO,
  TEXT_END, RO_END, BSS_END, STACK_HIGH, STACK_LOW, HINT_EARLY, HINT_END, HINT_STORE,
  WRITE_END, LOOP_FOREVER, SHORT_WRITE, SKIP_COMMIT, DUP_COMMIT, REORDER, FLIP_WORD,
  HIGH_WORD, EXTRA_COMMIT, BAD_DEFER_INDEX, BAD_DEFER_VALUE, SKIP_DEFER, EXTRA_DEFER,
  HALT_ONE, INDEX_ONE, STATUS_ZERO, STATUS_THREE, VALUE_ONE, INDEX_ZERO, FLAG_TWO
} Probe;

/* Return the next original instruction. A skipped pair is a runtime
   omission. The static reader must still find all six call codes. */
static size_t fault_probe(RvAsm *a, const Image *im, Probe id, size_t next) {
  switch (id) {
    case READ_FIRST: rv_call(a, 241); break;
    case LENGTH_TWICE: case LATE_LEN: rv_call(a, 240); break;
    case BAD_LENGTH: rv_addi(a, 11, 11, 8); break;
    case HINT_BASE: rv_addi(a, 10, 21, 8); break;
    case HINT_ALIGN: rv_addi(a, 10, 21, 1); break;
    case READ_TWICE: rv_call(a, 241); break;
    case SKIP_READ: return site(im, 2) - 9;
    case FORCE_READ: return im->start + 14;
    case BAD_FD: rv_addi(a, 10, 0, 3); break;
    case WRITE_TWICE: rv_call(a, 2); break;
    case EARLY_COMMIT: rv_call(a, 16); break;
    case SKIP_WRITE: return next + 2;
    case LOAD_ZERO: rv_ld(a, 0, 0, 0); break;
    case LOAD_HIGH: rv_ld(a, 0, 0, -8); break;
    case LOAD_ALIGN: rv_i(a, 3, 3, 0, 3, 1); break;
    case STORE_ALIGN: rv_emit(a, 0x0001a0a3u); break; /* SW x0,1(gp) */
    case STORE_RX: rv_li(a, 28, 0x78001000); rv_sd(a, 0, 28, 0); break;
    case STORE_RO: rv_sw(a, 0, 4, 0); break;
    case TEXT_END:
      rv_li(a, 28, 0x78001000);
      rv_i(a, 3, 4, 0, 28, ((int32_t)a->len + 2) * 4);
      break;
    case RO_END: rv_i(a, 3, 4, 0, 4, 288); break;
    case BSS_END: rv_sd(a, 0, 3, 280); break;
    case STACK_HIGH: rv_ld(a, 0, 2, 0); break;
    case STACK_LOW: rv_li(a, 28, 0x77f00000); rv_sd(a, 0, 28, -8); break;
    case HINT_EARLY: rv_ld(a, 0, 21, 0); break;
    case HINT_END: rv_i(a, 3, 4, 0, 21, 32); break;
    case HINT_STORE: rv_sd(a, 0, 21, 0); break;
    case WRITE_END: rv_addi(a, 11, 3, 264); break;
    case LOOP_FOREVER: rv_emit(a, 0x6f); break;
    case SHORT_WRITE: rv_addi(a, 12, 0, 16); break;
    case SKIP_COMMIT: case SKIP_DEFER: return next + 2;
    case DUP_COMMIT: rv_call(a, 16); break;
    case REORDER: {
      /* Swap the complete first two rounds, including their index and data. */
      size_t c = site(im, 16), i;
      if (c < 14 || c + 18 > im->words || a->diag->set) return im->words;
      for (i = c - 14; i < c + 2; i++) {
        a->words[i] = insn(im, i + 16);
        a->words[i + 16] = insn(im, i);
      }
      break;
    }
    case FLIP_WORD: rv_i(a, 19, 4, 11, 11, 1); break;
    case HIGH_WORD: rv_li(a, 28, UINT64_C(1) << 32); rv_reg(a, 0, 6, 11, 11, 28); break;
    case EXTRA_COMMIT: rv_call(a, 16); rv_addi(a, 10, 0, 8); break;
    case BAD_DEFER_INDEX: rv_addi(a, 10, 0, 0); break;
    case BAD_DEFER_VALUE: rv_addi(a, 11, 0, 1); break;
    case EXTRA_DEFER: rv_call(a, 26); rv_addi(a, 10, 0, 8); break;
    case HALT_ONE: rv_addi(a, 10, 0, 1); break;
    /* The guest hashes the modified record after WRITE. */
    case INDEX_ONE: rv_addi(a, 28, 0, 1); rv_sd(a, 28, 3, 0); break;
    case STATUS_ZERO: rv_sd(a, 0, 3, 8); break;
    case STATUS_THREE: rv_addi(a, 28, 0, 3); rv_sd(a, 28, 3, 8); break;
    case VALUE_ONE: rv_addi(a, 28, 0, 1); rv_sd(a, 28, 3, 16); break;
    case INDEX_ZERO: rv_sd(a, 0, 3, 0); break;
    case FLAG_TWO: rv_addi(a, 28, 0, 2); rv_sd(a, 28, 3, 16); break;
  }
  return next;
}

static int probe_trials(const char *dir, const Image *im) {
  size_t start = im->start, read = start + 18, w = site(im, 2) - 1;
  size_t c = site(im, 16) - 1, d = site(im, 26) - 1, z = site(im, 0) - 1;
  char large[544];
  const struct {
    Trial trial;
    size_t at;
    void (*emit)(RvAsm *);
  } positive[] = {
    {LINE("word-ops", "OK", CALL_A, "0\n"), read, word_ops},
    {LINE("zero-divisor", "OK", CALL_A, "0\n"), read, zero_divisor},
    {LINE("branch-offsets", "OK", CALL_A, "0\n"), read, branch_offsets},
    {LINE("endpoints", "OK", CALL_A, "0\n"), read, endpoints},
    {LINE("fresh-state", "OK", CALL_E CALL_A, "72623859790382856\n0\n"), start, fresh_state}
  };
#define FAULT(name, code, at, probe) {LINE(name, code, CALL_A, ""), at, probe}
  const struct {
    Trial trial;
    size_t at;
    Probe id;
  } faults[] = {
    FAULT("read-first", "RV_ECALL", start + 3, READ_FIRST),
    FAULT("second-length", "RV_ECALL", start + 6, LENGTH_TWICE),
    FAULT("wrong-length", "RV_ECALL", start + 15, BAD_LENGTH),
    FAULT("bad-hint-target", "RV_ECALL", start + 15, HINT_BASE),
    FAULT("unaligned-hint", "RV_ECALL", start + 15, HINT_ALIGN),
    FAULT("second-read", "RV_ECALL", read, READ_TWICE),
    FAULT("skip-hint-read", "RV_ECALL", start + 15, SKIP_READ),
    {HEX("read-empty", "RV_ECALL", "", ""), start + 6, FORCE_READ},
    {{"read-oversize", "--raw-hint", "RV_ECALL", large, "", sizeof large},
     start + 6, FORCE_READ},
    FAULT("wrong-fd", "RV_ECALL", w, BAD_FD),
    FAULT("second-write", "RV_ECALL", w, WRITE_TWICE),
    FAULT("commit-first", "RV_ECALL", w, EARLY_COMMIT),
    FAULT("late-length", "RV_ECALL", c, LATE_LEN),
    FAULT("no-write", "RV_ECALL", w, SKIP_WRITE),
    FAULT("null-load", "RV_MEM", read, LOAD_ZERO),
    FAULT("high-load", "RV_MEM", read, LOAD_HIGH),
    FAULT("misaligned-load", "RV_MEM", read, LOAD_ALIGN),
    FAULT("misaligned-store", "RV_MEM", read, STORE_ALIGN),
    FAULT("text-store", "RV_MEM", read, STORE_RX),
    FAULT("ro-store", "RV_MEM", read, STORE_RO),
    FAULT("past-text", "RV_MEM", read, TEXT_END),
    FAULT("past-ro", "RV_MEM", read, RO_END),
    FAULT("past-bss", "RV_MEM", read, BSS_END),
    FAULT("stack-above", "RV_MEM", read, STACK_HIGH),
    FAULT("stack-below", "RV_MEM", read, STACK_LOW),
    FAULT("hint-before", "RV_MEM", start + 15, HINT_EARLY),
    FAULT("hint-beyond", "RV_MEM", read, HINT_END),
    FAULT("hint-store", "RV_MEM", read, HINT_STORE),
    FAULT("write-range", "RV_MEM", w, WRITE_END),
    FAULT("self-jump", "RV_FUEL", read, LOOP_FOREVER),
    FAULT("short-write", "RV_COMMIT", w, SHORT_WRITE),
    FAULT("skip-word", "RV_COMMIT", c + 7 * 16, SKIP_COMMIT),
    FAULT("duplicate-word", "RV_COMMIT", c, DUP_COMMIT),
    FAULT("reorder-word", "RV_COMMIT", w, REORDER),
    FAULT("corrupt-word", "RV_COMMIT", c + 7 * 16, FLIP_WORD),
    FAULT("upper-word", "RV_COMMIT", c, HIGH_WORD),
    FAULT("extra-word", "RV_COMMIT", c + 7 * 16, EXTRA_COMMIT),
    FAULT("deferred-index", "RV_COMMIT", d + 4, BAD_DEFER_INDEX),
    FAULT("deferred-value", "RV_COMMIT", d, BAD_DEFER_VALUE),
    FAULT("deferred-missing", "RV_COMMIT", d + 7 * 4, SKIP_DEFER),
    FAULT("deferred-extra", "RV_COMMIT", d + 7 * 4, EXTRA_DEFER),
    FAULT("bad-halt", "RV_EXIT", z, HALT_ONE),
    FAULT("wrong-index", "RV_EXIT", w, INDEX_ONE),
    {LINE("wrong-status", "RV_EXIT", CALL_C, ""), w, STATUS_ZERO},
    FAULT("bad-status", "RV_EXIT", w, STATUS_THREE),
    {LINE("refused-value", "RV_EXIT", CALL_C, ""), w, VALUE_ONE},
    {{"malformed-index", "--no-hint", "RV_EXIT", "", "", 0}, w, INDEX_ZERO},
    {HEX("malformed-value", "RV_EXIT", "", ""), w, VALUE_ONE},
    {LINE("noncanonical-flag", "RV_EXIT", "cheap 101\n", ""), w, FLAG_TWO}
  };
#undef FAULT
  size_t i;
  memset(large, '0', sizeof large);
  for (i = 0; i < EDIT_COUNT(positive) + EDIT_COUNT(faults); i++) {
    int good = i < EDIT_COUNT(positive), ok;
    size_t j = good ? i : i - EDIT_COUNT(positive);
    const Trial *trial = good ? &positive[j].trial : &faults[j].trial;
    size_t at = good ? positive[j].at : faults[j].at, next = at + 1;
    Diag diag = {0};
    RvAsm a = {.diag = &diag, .name = trial->name};
    begin_trial(&a, im);
    if (good && positive[j].emit == fresh_state) {
      ok = redirect_before(&a, im, at);
      if (ok) {
        fresh_state(&a);
        rv_emit(&a, insn(im, at));
        resume_at(&a, next);
        ok = next < im->words && save_trial(dir, im, &a, trial);
      }
    } else {
      ok = redirect(&a, im, at);
      if (ok) {
        if (good) positive[j].emit(&a);
        else next = fault_probe(&a, im, faults[j].id, next);
        resume_at(&a, next);
        ok = next < im->words && save_trial(dir, im, &a, trial);
      }
    }
    free(a.words);
    if (!ok) {
      fprintf(stderr, "rvcheck: cannot build %s\n", trial->name);
      return 0;
    }
  }
  return 1;
}
#undef ARGS31
#undef BAD_CALL
#undef CALL_E
#undef CALL_C
#undef CALL_A
#undef HEX
#undef LINE

static int build_fixtures(const char *dir, Image *kit, Image *forms, Image *big) {
  unsigned char halt[8576];
  Image last;
  static const struct { const char *name; size_t length; } cuts[] = {
    {"empty", 0}, {"short-header", 63}, {"short-program-table", 287}, {"short-note", 8575}
  };
  size_t i;
  if (kit->size != 8576 || kit->words != 440 || kit->ro != 8192) return 0;
  *forms = *kit;
  forms->p = malloc(kit->size + 1);
  if (!forms->p) return 0;
  memcpy(forms->p, kit->p, kit->size);
  forms->p[kit->size] = 0;
  form_text(forms);
  last = *forms;
  last.p = halt;
  memcpy(halt, forms->p, sizeof halt);
  rv_put32(halt + 4096 + 438 * 4, 0x293);
  rv_put32(halt + 4096 + 439 * 4, 0x73);
  if (!layout(forms) || !layout(&last) || !limit_fixture(big, kit)
      || !fixture_file(dir, "entries", kit->p, kit->size, "OK")
      || !fixture_file(dir, "forms", forms->p, forms->size, "OK")
      || !fixture_file(dir, "limits", big->p, big->size, "OK")
      || !one_entry(dir, kit)
      || !fixture_file(dir, "final-halt", halt, sizeof halt, "OK")) return 0;
  if (printf("absent --check 2 USAGE\n") < 0) return 0;
  for (i = 0; i < EDIT_COUNT(cuts); i++)
    if (cuts[i].length >= kit->size
        || !fixture_file(dir, cuts[i].name, kit->p, cuts[i].length, "RV_ELF")) return 0;
  return fixture_file(dir, "trailing", forms->p, forms->size + 1, "RV_ELF")
    && fixture_file(dir, "oversize", big->p, big->size + 1, "RV_ELF")
    && edit_group(dir, kit, elf_edits, EDIT_COUNT(elf_edits), "RV_ELF")
    && edit_case(dir, big, &duplicate_name, "RV_ELF")
    && edit_group(dir, kit, tag_edits, EDIT_COUNT(tag_edits), "RV_ELF")
    && edit_group(dir, forms, opcode_edits, EDIT_COUNT(opcode_edits), "RV_OPCODE")
    && edit_group(dir, big, limit_edits, EDIT_COUNT(limit_edits), "RV_OPCODE")
    && edit_group(dir, forms, end_edits, EDIT_COUNT(end_edits), "RV_OPCODE")
    && edit_case(dir, &last, &last_call, "RV_OPCODE")
    && edit_group(dir, forms, call_edits, EDIT_COUNT(call_edits), "RV_ECALL")
    && pinned_trials(dir, kit) && host_trials(dir, kit) && invalid_runs(dir, kit)
    && arithmetic_trials(dir) && probe_trials(dir, kit)
    && !fflush(stdout);
}
#undef EDIT_COUNT

static int save_images(const char *dir, int all) {
  Arena a;
  IrProgram p = {0};
  Image im = {0}, forms = {0}, big = {0};
  int ok;
  if (!*dir || strlen(dir) > 4096 - sizeof "/entries.elf") return 2;
  arena_init(&a, (size_t)1 << 27);
  ok = load_image(&kit_image, &a, &p, &im) && layout(&im) && note_rows(&im, &p, 76)
    && guest_edges(&im) && dispatch_paths(&im, &p) && public_record(&im)
    && public_write(&im) && sha_block(&im) && round_loops(&im) && commit_words(&im)
    && (all ? build_fixtures(dir, &im, &forms, &big)
            : fixture_file(dir, "entries", im.p, im.size, NULL));
  free(big.p);
  free(forms.p);
  free(im.p);
  arena_release(&a);
  if (!ok) fprintf(stderr, "rvcheck: cannot create %s/%s\n", dir, all ? "fixtures" : "entries.elf");
  return ok ? 0 : 1;
}

/* Run the real compiler with a flag where a file name belongs. Keep even
   an incorrect open of that relative path in the private test directory. */
static int flag_path(const char *dir, const char *flag) {
  char root[4096], exe[4096], src[4096];
  int n, m;
  if (strcmp(flag, "--runtime") && strcmp(flag, "-file")) return 2;
  if (!getcwd(root, sizeof root)) return 1;
  n = snprintf(exe, sizeof exe, "%s/build/langc", root);
  m = snprintf(src, sizeof src, "%s/examples/entries.lang", root);
  if (n < 0 || (size_t)n >= sizeof exe || m < 0 || (size_t)m >= sizeof src) return 1;
  if (chdir(dir)) return 1;
  execl(exe, exe, "--kit", "build", src, "--riscv", flag, (char *)NULL);
  return 1;
}

/* A full ELF cannot fit in this process's temporary file. Ask the OS to
   report a write error instead of terminating the compiler. */
static int limit_write(const char *out) {
  const struct rlimit size = {1024, 1024};
  if (signal(SIGXFSZ, SIG_IGN) == SIG_ERR || setrlimit(RLIMIT_FSIZE, &size)) return 1;
  execl("build/langc", "build/langc", "--kit", "build", "examples/entries.lang",
        "--riscv", out, (char *)NULL);
  return 1;
}

int main(int argc, char **argv) {
  size_t n = sizeof cases / sizeof cases[0], i, j, passed = 0;
  int instructions, images;
  if (argc == 3 && !strcmp(argv[1], "--grid")) return check_grid(argv[2]);
  if (argc == 3 && !strcmp(argv[1], "--image")) return save_images(argv[2], 0);
  if (argc == 3 && !strcmp(argv[1], "--fixtures")) return save_images(argv[2], 1);
  if (argc == 4 && !strcmp(argv[1], "--flag-path")) return flag_path(argv[2], argv[3]);
  if (argc == 3 && !strcmp(argv[1], "--limit-write")) return limit_write(argv[2]);
  if (argc != 1) {
    fprintf(stderr, "usage: rvchecktool [--image DIR | --fixtures DIR | --grid DIR | "
            "--flag-path DIR FLAG | --limit-write OUT]\n");
    return 2;
  }
  if (n != 29 + 20) {
    fprintf(stderr, "FAIL rvcheck count %zu\n", n);
    return 1;
  }
  for (i = 0; i < n; i++) {
    for (j = 0; j < i; j++)
      if (!strcmp(cases[i].label, cases[j].label)) {
        fprintf(stderr, "FAIL rvcheck duplicate %s\n", cases[i].label);
        return 1;
      }
    if (check_case(&cases[i]))
      passed++;
  }
  printf("rvcheck: %zu/%zu scalar checks passed\n", passed, n);
  instructions = check_instructions(n);
  images = check_images();
  return instructions && images && passed == n ? 0 : 1;
}
