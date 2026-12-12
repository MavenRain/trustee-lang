#include "riscv.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
  Diag *diag;
  const char *name;
  uint32_t *words;
  size_t len, cap;
  size_t pending, last_target;
} RvAsm;

typedef struct {
  size_t pos, head;
  int bound;
} RvLabel;

enum {
  RV_MAX_INSNS = 262144, RV_MAX_ENTRIES = 1024, RV_MAX_LOCALS = 255,
  RV_MAX_DEPTH = 200, RV_MAX_VISITS = 524288,
  RV_SP = 2, RV_TMP = 6, RV_FP = 8, RV_A0 = 10, RV_A1 = 11, RV_HINT = 21
};

static int rv_limit(RvAsm *a, const char *message) {
  return diag_fail(a->diag, "RISCV_LIMIT", a->name, "%s", message);
}

static void rv_emit(RvAsm *a, uint32_t word) {
  if (a->diag->set) return;
  if (a->len >= RV_MAX_INSNS) {
    rv_limit(a, "more than 262144 instructions");
    return;
  }
  if (a->len == a->cap) {
    size_t cap = a->cap ? a->cap * 2 : 128;
    uint32_t *words;
    if (cap > RV_MAX_INSNS || cap > SIZE_MAX / sizeof *words) {
      rv_limit(a, "instruction buffer too large");
      return;
    }
    words = realloc(a->words, cap * sizeof *words);
    if (!words) {
      diag_fail(a->diag, "OOM", a->name, "no memory for instructions");
      return;
    }
    a->words = words;
    a->cap = cap;
  }
  a->words[a->len++] = word;
}

/* Opcodes, function codes and registers are fixed by the writer. */
static void rv_reg(RvAsm *a, unsigned f7, unsigned f3, unsigned rd, unsigned x, unsigned y) {
  rv_emit(a, (f7 << 25) | (y << 20) | (x << 15) | (f3 << 12) | (rd << 7) | 0x33u);
}

static int rv_signed12(RvAsm *a, int32_t imm) {
  return (imm >= -2048 && imm <= 2047) || rv_limit(a, "immediate out of range");
}

static void rv_i(RvAsm *a, unsigned op, unsigned f3, unsigned rd, unsigned x, int32_t imm) {
  if (rv_signed12(a, imm))
    rv_emit(a, ((uint32_t)imm << 20) | (x << 15) | (f3 << 12) | (rd << 7) | op);
}

static void rv_addi(RvAsm *a, unsigned rd, unsigned x, int32_t imm) {
  rv_i(a, 0x13, 0, rd, x, imm);
}

static int rv_offset(RvAsm *a, int32_t offset) {
  return !(offset % 8) || rv_limit(a, "unaligned doubleword");
}

static void rv_ld(RvAsm *a, unsigned rd, unsigned base, int32_t offset) {
  if (rv_offset(a, offset)) rv_i(a, 3, 3, rd, base, offset);
}

static void rv_sd(RvAsm *a, unsigned src, unsigned base, int32_t offset) {
  uint32_t u;
  if (!rv_offset(a, offset) || !rv_signed12(a, offset)) return;
  u = (uint32_t)offset & 4095u;
  rv_emit(a, ((u >> 5) << 25) | (src << 20) | (base << 15)
          | (3u << 12) | ((u & 31u) << 7) | 0x23u);
}

/* The low digit is a signed ADDI operand. Compensate for a negative digit
   in the upper part. Each recursive step removes at least 11 bits. */
static void rv_li(RvAsm *a, unsigned rd, uint64_t v) {
  int32_t lo = (int32_t)(v & 4095u);
  if (lo >= 2048) lo -= 4096;
  if (v <= 2047 || v >= UINT64_MAX - 2047) {
    rv_addi(a, rd, 0, lo);
  } else if (v <= INT32_MAX || v >= UINT64_MAX - INT32_MAX) {
    uint32_t high = (uint32_t)(v & 0xfffff000u);
    if (lo < 0) high += 4096u;
    rv_emit(a, high | (rd << 7) | 0x37u);
    if (lo) rv_i(a, 0x1b, 0, rd, rd, lo);
  } else {
    rv_li(a, rd, (v >> 12) + (lo < 0));
    rv_i(a, 0x13, 1, rd, rd, 12);
    if (lo) rv_addi(a, rd, rd, lo);
  }
}

static uint32_t rv_b_word(RvAsm *a, unsigned f3, unsigned x, unsigned y, int32_t delta) {
  uint32_t u;
  if (delta % 4 || delta < -4096 || delta >= 4096) {
    rv_limit(a, "invalid branch displacement");
    return 0;
  }
  u = (uint32_t)delta;
  return (((u >> 12) & 1u) << 31) | (((u >> 5) & 63u) << 25)
    | (y << 20) | (x << 15) | (f3 << 12) | (((u >> 1) & 15u) << 8)
    | (((u >> 11) & 1u) << 7) | 0x63u;
}

static uint32_t rv_j_word(RvAsm *a, int32_t delta) {
  uint32_t u;
  if (delta % 4 || delta < -1048576 || delta >= 1048576) {
    rv_limit(a, "invalid jump displacement");
    return 0;
  }
  u = (uint32_t)delta;
  return (((u >> 20) & 1u) << 31) | (((u >> 1) & 1023u) << 21)
    | (((u >> 11) & 1u) << 20) | (u & 0xff000u) | 0x6fu;
}

static void rv_target(RvAsm *a, size_t target) {
  if (target > a->last_target) a->last_target = target;
}

static void rv_patch(RvAsm *a, size_t site, size_t target) {
  int32_t delta;
  if (site >= a->len || target >= RV_MAX_INSNS) {
    rv_limit(a, "jump outside text");
    return;
  }
  delta = ((int32_t)target - (int32_t)site) * 4;
  a->words[site] = rv_j_word(a, delta);
  rv_target(a, target);
}

/* Unresolved words hold the previous site plus one. Zero ends the chain.
   Grow the vector before changing the label, even for a backward jump. */
static void rv_jump(RvAsm *a, RvLabel *l) {
  size_t site = a->len;
  rv_emit(a, (uint32_t)l->head);
  if (a->diag->set) return;
  if (l->bound) {
    rv_patch(a, site, l->pos);
  } else {
    l->head = site + 1;
    a->pending++;
  }
}

static void rv_bind(RvAsm *a, RvLabel *l) {
  if (a->diag->set) return;
  if (l->bound) {
    rv_limit(a, "label already bound");
    return;
  }
  l->bound = 1;
  l->pos = a->len;
  while (l->head && !a->diag->set) {
    size_t site = l->head - 1;
    if (site >= a->len || !a->pending) {
      rv_limit(a, "invalid jump chain");
      return;
    }
    l->head = a->words[site];
    a->pending--;
    rv_patch(a, site, l->pos);
  }
}

static int rv_finish(RvAsm *a) {
  if (a->diag->set) return 0;
  if (a->pending) return rv_limit(a, "unbound label");
  if (!a->len || a->last_target >= a->len) return rv_limit(a, "incomplete text");
  return 1;
}

/* Count the root block, each statement and each expression, including
   repeated references. This pass bounds all later emission walks. */
typedef struct {
  Diag *diag;
  const IrFunc *fn;
  unsigned visits;
} RvCheck;

static int rv_invalid(RvCheck *v, const char *msg) {
  return diag_fail(v->diag, "REFUSE_LOWER", v->fn->name, "%s", msg);
}

static int rv_visit(RvCheck *v, unsigned depth) {
  if (depth > RV_MAX_DEPTH)
    return diag_fail(v->diag, "RISCV_DEPTH", v->fn->name, "more than 200 active IR nodes");
  if (v->visits >= RV_MAX_VISITS)
    return diag_fail(v->diag, "RISCV_LIMIT", v->fn->name, "too many IR visits");
  v->visits++;
  return 1;
}

/* A read needs a type on all live paths. Any earlier write bars a SET. */
enum { RV_NAT = 1, RV_FLAG = 2, RV_NONZERO = 4, RV_WRITTEN = 8 };

typedef struct {
  unsigned char slot[RV_MAX_LOCALS];
  int returned;
} RvPath;

typedef struct RvGuard RvGuard;
struct RvGuard {
  const IrExpr *value;
  const RvGuard *outer;
};

static unsigned rv_type(IrScalar type) {
  switch (type) {
    case IR_SCALAR_NAT: return RV_NAT;
    case IR_SCALAR_FLAG: return RV_FLAG;
    case IR_SCALAR_U256:
    case IR_SCALAR_ADDR:
    case IR_SCALAR_BYTES32:
      break;
  }
  return 0;
}

static int rv_guarded(const RvGuard *g, const IrExpr *e) {
  /* The lowerer reuses the exact tested tree for a compound witness. */
  for (; g; g = g->outer)
    if (g->value == e) return 1;
  return 0;
}

static unsigned rv_op_type(IrOp op) {
  switch (op) {
    case IR_OP_ADD:
    case IR_OP_SUB:
    case IR_OP_MUL:
    case IR_OP_DIV:
    case IR_OP_MOD:
      return RV_NAT;
    case IR_OP_EQ:
    case IR_OP_LE:
    case IR_OP_ADD_CARRY:
    case IR_OP_MUL_CARRY:
      return RV_FLAG;
    case IR_OP_OR:
    case IR_OP_LT:
    case IR_OP_MIN:
    case IR_OP_KECCAK:
    case IR_OP_WORD_ADD:
    case IR_OP_WORD_MUL:
      break;
  }
  return 0;
}

static unsigned rv_value(RvCheck *v, const RvPath *path, const RvGuard *g,
                         const IrExpr *e, unsigned depth) {
  unsigned type, left, right;
  if (!rv_visit(v, depth)) return 0;
  if (!e) return rv_invalid(v, "missing operand");
  switch (e->kind) {
    case IR_EXPR_CONST:
      return RV_NAT | (e->value <= 1 ? RV_FLAG : 0) | (e->value ? RV_NONZERO : 0);
    case IR_EXPR_LOCAL:
      if (e->local >= v->fn->local_count)
        return rv_invalid(v, "read outside local frame");
      if (!(path->slot[e->local] & (RV_NAT | RV_FLAG)))
        return rv_invalid(v, "local missing on a path");
      return path->slot[e->local] & (RV_NAT | RV_FLAG | RV_NONZERO);
    case IR_EXPR_BINARY:
      break;
    case IR_EXPR_LOAD:
    case IR_EXPR_WORD:
    case IR_EXPR_ENV:
    case IR_EXPR_SLOAD:
      return rv_invalid(v, "unsupported expression");
  }
  if (e->kind != IR_EXPR_BINARY) return rv_invalid(v, "invalid expression tag");
  type = rv_op_type(e->op);
  if (!type) return rv_invalid(v, "unsupported binary operation");
  left = rv_value(v, path, g, e->left, depth + 1);
  if (!(left & RV_NAT)) return rv_invalid(v, "expected a Nat operand");
  right = rv_value(v, path, g, e->right, depth + 1);
  if (!(right & RV_NAT)) return rv_invalid(v, "expected a Nat operand");
  if ((e->op == IR_OP_DIV || e->op == IR_OP_MOD) && !(right & RV_NONZERO))
    return rv_invalid(v, "divisor needs a nonzero witness");
  return type | (rv_guarded(g, e) ? RV_NONZERO : 0);
}

static void rv_merge(RvPath *yes, const RvPath *no, uint32_t count) {
  uint32_t i;
  if (yes->returned) {
    *yes = *no;
  } else if (!no->returned) {
    for (i = 0; i < count; i++) {
      unsigned x = yes->slot[i], y = no->slot[i];
      yes->slot[i] = (unsigned char)((x & y) | ((x | y) & RV_WRITTEN));
    }
  }
}

static const IrExpr *rv_zero_test(const IrExpr *e) {
  if (e->kind == IR_EXPR_BINARY && e->op == IR_OP_EQ) {
    if (e->right->kind == IR_EXPR_CONST && !e->right->value) return e->left;
    if (e->left->kind == IR_EXPR_CONST && !e->left->value) return e->right;
  }
  return NULL;
}

static int rv_scalar_stmt(IrStmtKind kind) {
  switch (kind) {
    case IR_STMT_SET:
    case IR_STMT_IF:
    case IR_STMT_RETURN:
      return 1;
    case IR_STMT_ALLOC:
    case IR_STMT_REPEAT:
    case IR_STMT_WHILE:
    case IR_STMT_SSTORE:
    case IR_STMT_REFUSE:
    case IR_STMT_STOP:
    case IR_STMT_LOG:
    case IR_STMT_CALL:
      break;
  }
  return 0;
}

static int rv_check_block(RvCheck *v, RvPath *path, const RvGuard *g,
                          IrBlock block, unsigned depth) {
  size_t i;
  if (!rv_visit(v, depth)) return 0;
  if (block.count > RV_MAX_VISITS - v->visits)
    return diag_fail(v->diag, "RISCV_LIMIT", v->fn->name, "too many statements");
  if (block.count && !block.items) return rv_invalid(v, "missing statements");
  for (i = 0; i < block.count; i++) {
    const IrStmt *s;
    unsigned value;
    if (path->returned) return rv_invalid(v, "unreachable statement");
    if (!rv_visit(v, depth + 1)) return 0;
    s = block.items[i];
    if (!s) return rv_invalid(v, "missing statement");
    if (!rv_scalar_stmt(s->kind)) return rv_invalid(v, "unsupported statement");
    if (s->kind == IR_STMT_SET) {
      if (s->local >= v->fn->local_count) return rv_invalid(v, "write outside local frame");
      if (path->slot[s->local] & RV_WRITTEN) return rv_invalid(v, "local already set");
    }
    value = rv_value(v, path, g, s->expr, depth + 2);
    if (!value) return 0;
    if (s->kind == IR_STMT_SET) {
      path->slot[s->local] = (unsigned char)(value | RV_WRITTEN);
    } else if (s->kind == IR_STMT_RETURN) {
      if (!(value & rv_type(v->fn->result))) return rv_invalid(v, "wrong return type");
      path->returned = 1;
    } else {
      RvPath no = *path;
      RvGuard guard = {rv_zero_test(s->expr), g};
      if (!(value & RV_FLAG)) return rv_invalid(v, "expected a Flag condition");
      if (guard.value && guard.value->kind == IR_EXPR_LOCAL)
        no.slot[guard.value->local] |= RV_NONZERO;
      if (!rv_check_block(v, path, g, s->body, depth + 2)
          || !rv_check_block(v, &no, guard.value ? &guard : g, s->otherwise, depth + 2))
        return 0;
      rv_merge(path, &no, v->fn->local_count);
    }
  }
  return 1;
}

static int rv_name(Diag *d, const char *s) {
  size_t n = 0;
  if (!s) return diag_fail(d, "REFUSE_LOWER", "-", "missing entry name");
  while (n <= 255 && s[n]) {
    char c = s[n];
    if (!(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
          || (n && ((c >= '0' && c <= '9') || c == '\''))))
      return diag_fail(d, "REFUSE_LOWER", "-", "invalid entry name");
    n++;
  }
  if (!n || n > 255)
    return diag_fail(d, "RISCV_LIMIT", "-", "entry name must have 1 to 255 bytes");
  return 1;
}

static int rv_check_ir(const IrProgram *p, Diag *d) {
  RvCheck v = {.diag = d};
  size_t i, j;
  if (d->set) return 0;
  if (!p || !p->func_count || !p->funcs)
    return diag_fail(d, "REFUSE_LOWER", "-", "missing scalar entries");
  if (p->func_count > RV_MAX_ENTRIES)
    return diag_fail(d, "RISCV_LIMIT", "-", "more than 1024 entries");
  for (i = 0; i < p->func_count; i++) {
    const IrFunc *f = p->funcs + i;
    RvPath path = {0};
    v.fn = f;
    if (!rv_name(d, f->name)) return 0;
    for (j = 0; j < i; j++)
      if (!strcmp(p->funcs[j].name, f->name)) return rv_invalid(&v, "duplicate entry name");
    if (f->param_count > 32 || f->local_count > RV_MAX_LOCALS)
      return diag_fail(d, "RISCV_LIMIT", f->name, "too many arguments or locals");
    if (f->param_count > f->local_count || (f->param_count && !f->params)
        || !rv_type(f->result))
      return rv_invalid(&v, "invalid entry signature");
    for (j = 0; j < f->param_count; j++) {
      unsigned type = rv_type(f->params[j]);
      if (!type) return rv_invalid(&v, "invalid parameter type");
      path.slot[j] = (unsigned char)(type | RV_WRITTEN);
    }
    if (!rv_check_block(&v, &path, NULL, f->body, 1)) return 0;
    if (!path.returned) return rv_invalid(&v, "missing return");
  }
  return 1;
}

/* a1 holds the left operand and a0 holds the right operand. The checked
   lowerer discharges Fits before emitting an ADD or MUL. */
static void rv_binary(RvAsm *a, IrOp op) {
  switch (op) {
    case IR_OP_ADD:
      rv_reg(a, 0, 0, RV_A0, RV_A1, RV_A0);
      return;
    case IR_OP_SUB:
      rv_reg(a, 0, 3, RV_TMP, RV_A1, RV_A0);
      rv_reg(a, 32, 0, RV_A0, RV_A1, RV_A0);
      rv_addi(a, RV_TMP, RV_TMP, -1);
      rv_reg(a, 0, 7, RV_A0, RV_A0, RV_TMP);
      return;
    case IR_OP_MUL:
      rv_reg(a, 1, 0, RV_A0, RV_A1, RV_A0);
      return;
    case IR_OP_EQ:
      rv_reg(a, 0, 4, RV_A0, RV_A1, RV_A0);
      rv_i(a, 0x13, 3, RV_A0, RV_A0, 1);
      return;
    case IR_OP_LE:
      rv_reg(a, 0, 3, RV_A0, RV_A0, RV_A1);
      rv_i(a, 0x13, 4, RV_A0, RV_A0, 1);
      return;
    case IR_OP_ADD_CARRY:
      rv_reg(a, 0, 0, RV_TMP, RV_A1, RV_A0);
      rv_reg(a, 0, 3, RV_A0, RV_TMP, RV_A1);
      return;
    case IR_OP_MUL_CARRY:
      rv_reg(a, 1, 3, RV_TMP, RV_A1, RV_A0);
      rv_reg(a, 0, 3, RV_A0, 0, RV_TMP);
      return;
    case IR_OP_DIV:
    case IR_OP_MOD:
      rv_reg(a, 1, op == IR_OP_DIV ? 5 : 7, RV_A0, RV_A1, RV_A0);
      return;
    case IR_OP_OR:
    case IR_OP_LT:
    case IR_OP_MIN:
    case IR_OP_KECCAK:
    case IR_OP_WORD_ADD:
    case IR_OP_WORD_MUL:
      break;
  }
  diag_fail(a->diag, "REFUSE_LOWER", a->name, "unsupported binary operation");
}

/* The first slot is at fp-frame. The largest frame needs offset -2048.
   One aligned spill per active binary keeps all stack use below 5248 bytes. */
static int32_t rv_slot(int32_t frame, uint32_t local) {
  return (int32_t)local * 8 - frame;
}

static void rv_expr(RvAsm *a, int32_t frame, const IrExpr *e) {
  if (a->diag->set) return;
  if (e->kind == IR_EXPR_CONST) {
    rv_li(a, RV_A0, e->value);
  } else if (e->kind == IR_EXPR_LOCAL) {
    rv_ld(a, RV_A0, RV_FP, rv_slot(frame, e->local));
  } else {
    rv_expr(a, frame, e->left);
    rv_addi(a, RV_SP, RV_SP, -16);
    rv_sd(a, RV_A0, RV_SP, 0);
    rv_expr(a, frame, e->right);
    rv_ld(a, RV_A1, RV_SP, 0);
    rv_addi(a, RV_SP, RV_SP, 16);
    rv_binary(a, e->op);
  }
}

/* Return true when no arm can fall through. A BNE skips one JAL, so a
   conditional can span the full text range without a long B immediate. */
static int rv_block(RvAsm *a, int32_t frame, IrBlock block, RvLabel *done) {
  size_t i;
  for (i = 0; i < block.count && !a->diag->set; i++) {
    const IrStmt *s = block.items[i];
    rv_expr(a, frame, s->expr);
    if (s->kind == IR_STMT_RETURN) {
      rv_jump(a, done);
      return 1;
    }
    if (s->kind == IR_STMT_SET) {
      rv_sd(a, RV_A0, RV_FP, rv_slot(frame, s->local));
    } else {
      RvLabel other = {0}, join = {0};
      int yes, no;
      rv_target(a, a->len + 2);
      rv_emit(a, rv_b_word(a, 1, RV_A0, 0, 8));
      rv_jump(a, &other);
      yes = rv_block(a, frame, s->body, done);
      if (!yes) rv_jump(a, &join);
      rv_bind(a, &other);
      no = rv_block(a, frame, s->otherwise, done);
      if (!yes) rv_bind(a, &join);
      if (yes && no) return 1;
    }
  }
  return 0;
}

static void rv_entry(RvAsm *a, const IrFunc *f, RvLabel *done) {
  int32_t frame = 16 * (((int32_t)f->local_count + 1) / 2);
  uint32_t i;
  a->name = f->name;
  rv_addi(a, RV_FP, RV_SP, 0);
  if (frame) rv_addi(a, RV_SP, RV_SP, -frame);
  for (i = 0; i < f->param_count; i++) {
    rv_ld(a, RV_A0, RV_HINT, 8 + (int32_t)i * 8);
    rv_sd(a, RV_A0, RV_FP, rv_slot(frame, i));
  }
  rv_block(a, frame, f->body, done);
}

void rv_text_free(RvText *text) {
  free(text->words);
  free(text->entries);
  *text = (RvText){0};
}

/* Keep the scalar code at word zero. The image writer continues in the
   same vector and reuses the entry table for the checked dispatch. */
static size_t *rv_scalar_text(RvAsm *a, const IrProgram *program) {
  RvLabel done = {0};
  size_t i, *entries;
  if (!rv_check_ir(program, a->diag)) return NULL;
  entries = calloc(program->func_count, sizeof *entries);
  if (!entries) {
    diag_fail(a->diag, "OOM", "-", "no memory for entry positions");
    return NULL;
  }
  for (i = 0; i < program->func_count && !a->diag->set; i++) {
    entries[i] = a->len;
    rv_entry(a, program->funcs + i, &done);
  }
  a->name = NULL;
  rv_bind(a, &done);
  rv_addi(a, RV_SP, RV_FP, 0);
  if (!rv_finish(a)) {
    free(entries);
    return NULL;
  }
  return entries;
}

int rv_write_text(const IrProgram *program, RvText *out, Diag *diag) {
  RvAsm a = {.diag = diag};
  if (!out) {
    diag_fail(diag, "REFUSE_LOWER", "-", "missing text output");
    return 1;
  }
  *out = (RvText){0};
  out->entries = rv_scalar_text(&a, program);
  if (!out->entries) {
    free(a.words);
    return 1;
  }
  out->words = a.words;
  out->count = a.len;
  out->entry_count = program->func_count;
  return 0;
}

enum {
  RV_GP = 3, RV_TP = 4, RV_CALL = 5, RV_BYTE = 7, RV_A2 = 12,
  RV_W = 13, RV_K = 14, RV_END = 15, RV_LEN = 20, RV_INDEX = 22,
  RV_STATE = 20, RV_SCHEDULE = 24,
  RV_PAGE = 4096, RV_STACK_TOP = 0x78000000, RV_TEXT_ADDR = 0x78001000,
  RV_RO_SIZE = 288, RV_BSS_SIZE = 280,
  RV_DESC_MAX = 307208, RV_FILE_MAX = 1360188
};

/* Each syscall has one entry point. No label splits the two words. */
static void rv_call(RvAsm *a, int32_t code) {
  rv_addi(a, RV_CALL, 0, code);
  rv_emit(a, 0x73u);
}

static void rv_sw(RvAsm *a, unsigned src, unsigned base, int32_t off) {
  uint32_t u;
  if (off % 4) {
    rv_limit(a, "unaligned word store");
    return;
  }
  if (!rv_signed12(a, off)) return;
  u = (uint32_t)off & 4095u;
  rv_emit(a, ((u >> 5) << 25) | (src << 20) | (base << 15)
          | (2u << 12) | ((u & 31u) << 7) | 0x23u);
}

static void rv_lwu(RvAsm *a, unsigned rd, unsigned base, int32_t off) {
  if (off % 4) rv_limit(a, "unaligned word load");
  else rv_i(a, 3, 6, rd, base, off);
}

static void rv_addw(RvAsm *a, unsigned rd, unsigned x, unsigned y) {
  rv_emit(a, (y << 20) | (x << 15) | (rd << 7) | 0x3bu);
}

static void rv_big_word(RvAsm *a, unsigned rd, int32_t offset) {
  int32_t i;
  rv_i(a, 3, 4, rd, RV_GP, offset);
  for (i = 1; i < 4; i++) {
    rv_i(a, 0x13, 1, rd, rd, 8);
    rv_i(a, 3, 4, RV_BYTE, RV_GP, offset + i);
    rv_reg(a, 0, 6, rd, rd, RV_BYTE);
  }
}

/* Only the low 32 bits enter the next word operation or store. */
static void rv_rotr(RvAsm *a, unsigned rd, unsigned x, int32_t shift) {
  rv_i(a, 0x1b, 5, rd, x, shift);
  rv_i(a, 0x1b, 1, 28, x, 32 - shift);
  rv_reg(a, 0, 6, rd, rd, 28);
}

/* All four SHA functions use x7 and x28 as scratch. */
static void rv_sigma(RvAsm *a, unsigned rd, unsigned x, int32_t p, int32_t q,
                     int32_t r, int small) {
  rv_rotr(a, rd, x, p);
  rv_rotr(a, 7, x, q);
  rv_reg(a, 0, 4, rd, rd, 7);
  if (small) rv_i(a, 0x1b, 5, 7, x, r);
  else rv_rotr(a, 7, x, r);
  rv_reg(a, 0, 4, rd, rd, 7);
}

/* A schedule pointer advances by four bytes on each pass. */
static void rv_repeat(RvAsm *a, size_t loop, unsigned end) {
  if (a->diag->set) return;
  rv_emit(a, rv_b_word(a, 1, RV_W, end, ((int32_t)loop - (int32_t)a->len) * 4));
}

static void rv_schedule(RvAsm *a) {
  int32_t off;
  size_t loop;
  for (off = 0; off < 24; off += 4) {
    rv_big_word(a, RV_TMP, off);
    rv_sw(a, RV_TMP, RV_GP, RV_SCHEDULE + off);
  }
  /* W[6] starts with the pad bit. W[15] counts all three fields. */
  rv_emit(a, 0x80000037u | (RV_TMP << 7));
  rv_sw(a, RV_TMP, RV_GP, RV_SCHEDULE + 24);
  for (off = 28; off < 60; off += 4) rv_sw(a, 0, RV_GP, RV_SCHEDULE + off);
  rv_addi(a, RV_TMP, 0, 192);
  rv_sw(a, RV_TMP, RV_GP, RV_SCHEDULE + 60);

  rv_addi(a, RV_W, RV_GP, RV_SCHEDULE + 64);
  rv_addi(a, RV_K, RV_GP, RV_SCHEDULE + 256);
  loop = a->len;
  rv_lwu(a, RV_A0, RV_W, -60);
  rv_sigma(a, RV_TMP, RV_A0, 7, 18, 3, 1);
  rv_lwu(a, RV_A0, RV_W, -8);
  rv_sigma(a, RV_A1, RV_A0, 17, 19, 10, 1);
  rv_addw(a, RV_TMP, RV_TMP, RV_A1);
  rv_lwu(a, RV_A0, RV_W, -64);
  rv_addw(a, RV_TMP, RV_TMP, RV_A0);
  rv_lwu(a, RV_A0, RV_W, -28);
  rv_addw(a, RV_A0, RV_TMP, RV_A0);
  rv_sw(a, RV_A0, RV_W, 0);
  rv_addi(a, RV_W, RV_W, 4);
  rv_repeat(a, loop, RV_K);
}

/* The record is complete. Reuse x20..x27 for the eight state words. */
static void rv_compress(RvAsm *a) {
  enum { A = RV_STATE, B, C, D, E, F, G, H };
  unsigned i;
  size_t loop;
  for (i = 0; i < 8; i++) rv_lwu(a, A + i, RV_TP, 256 + (int32_t)i * 4);
  rv_addi(a, RV_W, RV_GP, RV_SCHEDULE);
  rv_addi(a, RV_K, RV_TP, 0);
  rv_addi(a, RV_END, RV_GP, RV_SCHEDULE + 256);
  loop = a->len;

  /* T1 = h + Sigma1(e) + Ch(e,f,g) + K[i] + W[i]. */
  rv_sigma(a, RV_TMP, E, 6, 11, 25, 0);
  rv_reg(a, 0, 4, 7, F, G);
  rv_reg(a, 0, 7, 7, E, 7);
  rv_reg(a, 0, 4, 7, G, 7);
  rv_addw(a, RV_A0, H, RV_TMP);
  rv_addw(a, RV_A0, RV_A0, 7);
  rv_lwu(a, RV_TMP, RV_K, 0);
  rv_addw(a, RV_A0, RV_A0, RV_TMP);
  rv_lwu(a, RV_TMP, RV_W, 0);
  rv_addw(a, RV_A0, RV_A0, RV_TMP);

  /* T2 = Sigma0(a) + Maj(a,b,c). */
  rv_sigma(a, RV_TMP, A, 2, 13, 22, 0);
  rv_reg(a, 0, 7, 7, A, B);
  rv_reg(a, 0, 6, 28, A, B);
  rv_reg(a, 0, 7, 28, C, 28);
  rv_reg(a, 0, 6, 7, 7, 28);
  rv_addw(a, RV_A1, RV_TMP, 7);
  rv_addi(a, H, G, 0);
  rv_addi(a, G, F, 0);
  rv_addi(a, F, E, 0);
  rv_addw(a, E, D, RV_A0);
  rv_addi(a, D, C, 0);
  rv_addi(a, C, B, 0);
  rv_addi(a, B, A, 0);
  rv_addw(a, A, RV_A0, RV_A1);
  rv_addi(a, RV_W, RV_W, 4);
  rv_addi(a, RV_K, RV_K, 4);
  rv_repeat(a, loop, RV_END);
}

static void rv_publish(RvAsm *a) {
  unsigned i;
  rv_sd(a, RV_INDEX, RV_GP, 0);
  rv_sd(a, RV_A1, RV_GP, 8);
  rv_sd(a, RV_A0, RV_GP, 16);
  rv_addi(a, RV_A0, 0, 13);
  rv_addi(a, RV_A1, RV_GP, 0);
  rv_addi(a, RV_A2, 0, 24);
  rv_call(a, 2);
  rv_schedule(a);
  rv_compress(a);

  /* Reuse each spent schedule slot to reverse a digest word. LBU and
     SLLI leave all bits above bit 31 clear for COMMIT. */
  for (i = 0; i < 8; i++) {
    int32_t off = (int32_t)i * 4;
    rv_lwu(a, RV_TMP, RV_TP, 256 + off);
    rv_addw(a, RV_TMP, RV_TMP, RV_STATE + i);
    rv_sw(a, RV_TMP, RV_GP, RV_SCHEDULE + off);
    rv_big_word(a, RV_A1, RV_SCHEDULE + off);
    rv_addi(a, RV_A0, 0, (int32_t)i);
    rv_call(a, 0x10);
  }
  for (i = 0; i < 8; i++) {
    rv_addi(a, RV_A0, 0, (int32_t)i);
    rv_addi(a, RV_A1, 0, 0);
    rv_call(a, 0x1a);
  }
  rv_addi(a, RV_A0, 0, 0);
  rv_call(a, 0);
}

static void rv_skip(RvAsm *a, unsigned f3, unsigned x, unsigned y, RvLabel *otherwise) {
  rv_target(a, a->len + 2);
  rv_emit(a, rv_b_word(a, f3, x, y, 8));
  rv_jump(a, otherwise);
}

static int rv_guest(RvAsm *a, const IrProgram *p, size_t *entries, size_t *start) {
  RvLabel publish = {0}, refused = {0}, bad = {0};
  size_t i, j;

  /* The scalar epilogue falls through with a0 intact. The two error
     paths run before any stack change. Only bad calls lose the index. */
  rv_addi(a, RV_A1, 0, 0);
  rv_jump(a, &publish);
  rv_bind(a, &refused);
  rv_addi(a, RV_A1, 0, 1);
  rv_addi(a, RV_A0, 0, 0);
  rv_jump(a, &publish);
  rv_bind(a, &bad);
  rv_addi(a, RV_INDEX, 0, -1);
  rv_addi(a, RV_A1, 0, 2);
  rv_addi(a, RV_A0, 0, 0);
  rv_bind(a, &publish);
  rv_publish(a);
  rv_jump(a, &bad);

  for (i = 0; i < p->func_count && !a->diag->set; i++) {
    const IrFunc *f = p->funcs + i;
    RvLabel body = {.bound = 1, .pos = entries[i]};
    entries[i] = a->len;
    rv_addi(a, RV_TMP, 0, 8 + 8 * (int32_t)f->param_count);
    rv_skip(a, 0, RV_LEN, RV_TMP, &bad);
    for (j = 0; j < f->param_count; j++) {
      if (f->params[j] != IR_SCALAR_FLAG) continue;
      rv_ld(a, RV_TMP, RV_HINT, 8 + 8 * (int32_t)j);
      rv_i(a, 0x13, 3, RV_TMP, RV_TMP, 2);
      rv_skip(a, 1, RV_TMP, 0, &refused);
    }
    rv_jump(a, &body);
  }

  *start = a->len;
  rv_li(a, RV_SP, RV_STACK_TOP);
  /* Reserve three LUI sites for the final page addresses. */
  rv_emit(a, 0x37u | (RV_GP << 7));
  rv_emit(a, 0x37u | (RV_TP << 7));
  rv_emit(a, 0x37u | (RV_HINT << 7));
  rv_call(a, 0xf0);
  rv_addi(a, RV_LEN, RV_CALL, 0);
  rv_i(a, 0x13, 7, RV_TMP, RV_LEN, 7);
  rv_skip(a, 0, RV_TMP, 0, &bad);
  /* Unsigned (len - 8) < 257 admits exactly 8..264. */
  rv_addi(a, RV_TMP, RV_LEN, -8);
  rv_i(a, 0x13, 3, RV_TMP, RV_TMP, 257);
  rv_skip(a, 1, RV_TMP, 0, &bad);
  rv_addi(a, RV_A0, RV_HINT, 0);
  rv_addi(a, RV_A1, RV_LEN, 0);
  rv_call(a, 0xf1);
  rv_ld(a, RV_INDEX, RV_HINT, 0);
  for (i = 0; i < p->func_count && !a->diag->set; i++) {
    RvLabel guard = {.bound = 1, .pos = entries[i]};
    rv_addi(a, RV_TMP, 0, (int32_t)i);
    rv_skip(a, 1, RV_INDEX, RV_TMP, &guard);
  }
  rv_jump(a, &bad);
  return rv_finish(a);
}

/* All offsets in this layout are bytes. Only the code buffer uses words. */
typedef struct {
  size_t text, ro, note, desc, size;
  uint32_t entry, constants, bss, hint;
} RvLayout;

static size_t rv_round4(size_t n) {
  return (n + 3) & ~(size_t)3;
}

static int rv_layout(RvAsm *a, const IrProgram *p, size_t start, RvLayout *l) {
  size_t i, padded;
  if (!a->len || a->len > RV_MAX_INSNS || start >= a->len || a->len - start < 4)
    return rv_limit(a, "invalid start or text length");
  /* At most 1 MiB of text. Even the end of the hint page is below
     2^31, so all three page bases fit positive LUI instructions. */
  l->text = 4 * a->len;
  padded = (l->text + RV_PAGE - 1) & ~(size_t)(RV_PAGE - 1);
  l->ro = RV_PAGE + padded;
  l->note = l->ro + RV_RO_SIZE;
  l->entry = RV_TEXT_ADDR + (uint32_t)start * 4;
  l->constants = RV_TEXT_ADDR + (uint32_t)padded;
  l->bss = l->constants + RV_PAGE;
  l->hint = l->bss + RV_PAGE;
  if (RV_BSS_SIZE > RV_PAGE || 264 + 8 > RV_PAGE || l->hint > INT32_MAX - RV_PAGE)
    return rv_limit(a, "invalid guest pages");
  /* rv_check_ir bounded all names and signatures before this pass. */
  l->desc = 8;
  for (i = 0; i < p->func_count; i++) {
    const IrFunc *f = p->funcs + i;
    size_t bytes = 12 + rv_round4(strlen(f->name)) + rv_round4(f->param_count);
    if (bytes > RV_DESC_MAX - l->desc) return rv_limit(a, "entry table too large");
    l->desc += bytes;
  }
  if (l->note > RV_FILE_MAX - 20 - l->desc) return rv_limit(a, "image too large");
  l->size = l->note + 20 + l->desc;
  a->words[start + 1] |= l->bss;
  a->words[start + 2] |= l->constants;
  a->words[start + 3] |= l->hint;
  return 1;
}

/* FIPS 180-4 round constants and initial state for the read-only page. */
static const uint32_t RV_SHA256_K[64] = {
  0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
  0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
  0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
  0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
  0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
  0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
  0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
  0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
  0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
  0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
  0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
  0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
  0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
  0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
  0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
  0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static const uint32_t RV_SHA256_IV[8] = {
  0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
  0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
};

static void rv_put32(unsigned char *p, uint32_t v) {
  p[0] = (unsigned char)v;
  p[1] = (unsigned char)(v >> 8);
  p[2] = (unsigned char)(v >> 16);
  p[3] = (unsigned char)(v >> 24);
}

static void rv_put64(unsigned char *p, uint64_t v) {
  rv_put32(p, (uint32_t)v);
  rv_put32(p + 4, (uint32_t)(v >> 32));
}

static void rv_phdr(unsigned char *p, unsigned type, unsigned flags, size_t off,
                    uint32_t addr, size_t filesz, size_t memsz, unsigned align) {
  rv_put32(p, type);
  rv_put32(p + 4, flags);
  rv_put64(p + 8, off);
  rv_put64(p + 16, addr);
  rv_put64(p + 24, addr);
  rv_put64(p + 32, filesz);
  rv_put64(p + 40, memsz);
  rv_put64(p + 48, align);
}

static void rv_headers(unsigned char *image, const RvLayout *l) {
  static const unsigned char ident[] = {127, 'E', 'L', 'F', 2, 1, 1};
  memcpy(image, ident, sizeof ident);
  image[16] = 2;
  image[18] = 243;
  rv_put32(image + 20, 1);
  rv_put64(image + 24, l->entry);
  rv_put64(image + 32, 64);
  image[52] = 64;
  image[54] = 56;
  image[56] = 4;
  rv_phdr(image + 64, 1, 5, RV_PAGE, RV_TEXT_ADDR, l->text, l->text, RV_PAGE);
  rv_phdr(image + 120, 1, 4, l->ro, l->constants, RV_RO_SIZE, RV_RO_SIZE, RV_PAGE);
  rv_phdr(image + 176, 1, 6, 0, l->bss, 0, RV_BSS_SIZE, RV_PAGE);
  rv_phdr(image + 232, 4, 4, l->note, 0, 20 + l->desc, 20 + l->desc, 4);
}

static int rv_note(unsigned char *q, const IrProgram *p, size_t desc) {
  size_t i, j, left = desc - 8;
  rv_put32(q, 8);
  rv_put32(q + 4, (uint32_t)desc);
  rv_put32(q + 8, 1);
  memcpy(q + 12, "TRUSTEE", 8);
  rv_put32(q + 20, 1);
  rv_put32(q + 24, (uint32_t)p->func_count);
  q += 28;
  for (i = 0; i < p->func_count; i++) {
    const IrFunc *f = p->funcs + i;
    size_t n = strlen(f->name), names = rv_round4(n), args = rv_round4(f->param_count);
    size_t bytes = 12 + names + args;
    if (bytes > left) return 0;
    rv_put32(q, (uint32_t)n);
    memcpy(q + 4, f->name, n);
    rv_put32(q + 4 + names, (uint32_t)f->param_count);
    rv_put32(q + 8 + names, f->result == IR_SCALAR_FLAG);
    for (j = 0; j < f->param_count; j++)
      q[12 + names + j] = (unsigned char)(f->params[j] == IR_SCALAR_FLAG);
    q += bytes;
    left -= bytes;
  }
  return left == 0;
}

typedef size_t (*RvSink)(const void *, size_t, size_t, FILE *);

static int rv_image_to(const IrProgram *program, FILE *out, Diag *diag, RvSink sink) {
  RvAsm a = {.diag = diag};
  RvLayout l;
  size_t *entries, start, i;
  unsigned char *image = NULL;
  int rc = 1;
  if (diag->set) return 1;
  if (!out) {
    diag_fail(diag, "IO_WRITE", "-", "missing image stream");
    return 2;
  }
  entries = rv_scalar_text(&a, program);
  if (!entries || !rv_guest(&a, program, entries, &start)
      || !rv_layout(&a, program, start, &l)) goto done;

  /* Leave reserved fields and alignment gaps zero. Finish the entire
     object before the first write to the caller's stream. */
  image = calloc(l.size, 1);
  if (!image) {
    diag_fail(diag, "OOM", "-", "no memory for guest image");
    goto done;
  }
  rv_headers(image, &l);
  for (i = 0; i < a.len; i++) rv_put32(image + RV_PAGE + 4 * i, a.words[i]);
  for (i = 0; i < 64; i++) rv_put32(image + l.ro + 4 * i, RV_SHA256_K[i]);
  for (i = 0; i < 8; i++) rv_put32(image + l.ro + 256 + 4 * i, RV_SHA256_IV[i]);
  if (!rv_note(image + l.note, program, l.desc)) {
    rv_limit(&a, "inconsistent entry table size");
    goto done;
  }
  if (sink(image, 1, l.size, out) != l.size || fflush(out) || ferror(out)) {
    diag_fail(diag, "IO_WRITE", "-", "cannot write guest image");
    rc = 2;
  } else {
    rc = 0;
  }
done:
  free(image);
  free(entries);
  free(a.words);
  return rc;
}

int rv_write_elf(const IrProgram *program, FILE *out, Diag *diag) {
  return rv_image_to(program, out, diag, fwrite);
}
