/* Audited U256 primitive path law regressions (S4 U6, Q-S4-5b, R-2).
   Checks the closed table count pin, op names, guest-mode typing (positive
   and negative), differential eval across boundary U256 words, neutral/stuck
   behaviour, quoting, and conversion distinctness across laws. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "front/check.h"
#include "front/lexer.h"
#include "front/parser.h"

static const char *const EXPECTED_NAMES[U256_LAW_TOTAL] = {
  "u256AddComm",
  "u256AddAssoc",
  "u256AddZero",
  "u256AddSubCancel",
  "u256MinSub",
  "u256MinComm",
  "u256MinLeft",
  "u256MulDivMono"
};

/* Exact per-law and total check counts pinned for M3 coverage gating. */
static const uint64_t EXPECTED_LAW_CHECKS[U256_LAW_TOTAL] = {
  100u,  /* U256_ADD_COMM: 70 fit + 30 overflow stuck */
  524u,  /* U256_ADD_ASSOC: 512 + 3 + 9 fitting triples */
  10u,   /* U256_ADD_ZERO: all 10 words */
  100u,  /* U256_ADD_SUB_CANCEL: 55 a<=b + 45 a>b stuck */
  100u,  /* U256_MIN_SUB: all 100 pairs */
  100u,  /* U256_MIN_COMM: all 100 pairs */
  100u,  /* U256_MIN_LEFT: all 100 pairs */
  2919u  /* U256_MUL_DIV_MONO: 2916 valid quadruples + 3 stuck guards */
};

#define EXPECTED_EXTRA_CHECKS 37u
#define EXPECTED_TOTAL_CHECKS 3990u

static const U256 GRID[10] = {
  {{0u, 0u, 0u, 0u}},
  {{1u, 0u, 0u, 0u}},
  {{2u, 0u, 0u, 0u}},
  {{3u, 0u, 0u, 0u}},
  {{7u, 0u, 0u, 0u}},
  {{UINT64_MAX, 0u, 0u, 0u}},
  {{0u, 1u, 0u, 0u}},
  {{0u, 0u, 1u, 0u}},
  {{UINT64_MAX - 1u, UINT64_MAX, UINT64_MAX, UINT64_MAX}},
  {{UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX}}
};

#define GRID_LEN 10u

static Core make_word_core(const U256 *w) {
  Core c;
  memset(&c, 0, sizeof c);
  c.kind = CORE_WORD;
  c.nat = WORD_U256;
  c.word = w;
  return c;
}

static Core make_var_core(uint32_t idx) {
  Core c;
  memset(&c, 0, sizeof c);
  c.kind = CORE_VAR;
  c.index = idx;
  return c;
}

static Core make_op_core(Op op, uint32_t inst, const Core *const *args, uint32_t argc) {
  Core c;
  memset(&c, 0, sizeof c);
  c.kind = CORE_OP;
  c.op = op;
  c.inst = inst;
  c.args = args;
  c.argc = argc;
  return c;
}

static Core make_refl_yes_core(const Core *flag_yes) {
  Core c;
  memset(&c, 0, sizeof c);
  c.kind = CORE_PLAM;
  c.name = "_";
  c.b = flag_yes;
  return c;
}

static int check_guest_source(const char *label, const char *src, const char *want_code) {
  Arena arena;
  TokenList toks = {0};
  DeclList decls = {0};
  Machine m;
  Diag diag;
  int ok;
  arena_init(&arena, (size_t)1 << 22);
  diag_init(&diag);
  ok = lex_source(&arena, label, src, strlen(src), &toks, &diag)
    && parse_source(&arena, label, ORIGIN_PROGRAM, &toks, &decls, &diag)
    && check_program(&arena, &decls, &m, &diag, CHECK_GUEST);
  if (want_code == NULL) {
    if (!ok) {
      fprintf(stderr, "FAIL lawtool (%s): expected ok\n", label);
      diag_print(&diag, stderr);
      arena_release(&arena);
      return 0;
    }
  } else {
    if (ok) {
      fprintf(stderr, "FAIL lawtool (%s): expected %s, got ok\n", label, want_code);
      arena_release(&arena);
      return 0;
    }
    if (!diag.set || diag.code == NULL || strcmp(diag.code, want_code) != 0) {
      fprintf(stderr, "FAIL lawtool (%s): expected %s, got %s\n",
        label, want_code, diag.set && diag.code != NULL ? diag.code : "(none)");
      diag_print(&diag, stderr);
      arena_release(&arena);
      return 0;
    }
  }
  arena_release(&arena);
  return 1;
}

static int check_law_eval(Machine *m, const char *label, const Core *law_c, const Core *lhs_c, const Core *rhs_c) {
  const Value *p;
  const Value *vlhs;
  const Value *vrhs;
  const Value *e0;
  const Value *e1;
  m->fuel = 100000000ULL;
  p = eval_core(m, NULL, law_c);
  if (p == NULL || p->kind != VAL_PLAM || m->diag->set) {
    fprintf(stderr, "FAIL lawtool (%s): law did not evaluate to VAL_PLAM\n", label);
    return 0;
  }
  vlhs = eval_core(m, NULL, lhs_c);
  vrhs = eval_core(m, NULL, rhs_c);
  if (vlhs == NULL || vrhs == NULL || m->diag->set) {
    fprintf(stderr, "FAIL lawtool (%s): LHS or RHS failed to evaluate\n", label);
    return 0;
  }
  e0 = path_apply(m, p, val_iend(m, 0), NULL, NULL);
  e1 = path_apply(m, p, val_iend(m, 1), NULL, NULL);
  if (e0 == NULL || e1 == NULL) {
    fprintf(stderr, "FAIL lawtool (%s): path_apply at i0/i1 failed\n", label);
    return 0;
  }
  if (!conv_values(m, 0u, e0, vlhs)) {
    fprintf(stderr, "FAIL lawtool (%s): i0 endpoint does not convert with LHS\n", label);
    return 0;
  }
  if (!conv_values(m, 0u, e1, vrhs)) {
    fprintf(stderr, "FAIL lawtool (%s): i1 endpoint does not convert with RHS\n", label);
    return 0;
  }
  if (!conv_values(m, 0u, vlhs, vrhs)) {
    fprintf(stderr, "FAIL lawtool (%s): LHS does not convert with RHS\n", label);
    return 0;
  }
  return 1;
}

static int check_law_stuck(Machine *m, const char *label, U256Law law, const Env *env, const Core *law_c) {
  const Value *v;
  m->fuel = 100000000ULL;
  v = eval_core(m, env, law_c);
  if (v == NULL || m->diag->set) {
    fprintf(stderr, "FAIL lawtool (%s): stuck law raised diagnostic\n", label);
    return 0;
  }
  if (v->kind != VAL_STUCK || v->op != OP_U256_LAW || v->inst != (uint32_t)law) {
    fprintf(stderr, "FAIL lawtool (%s): expected VAL_STUCK(OP_U256_LAW, %u)\n", label, (unsigned)law);
    return 0;
  }
  return 1;
}

static void reset_scratch(Machine *m, Arena *scratch) {
  arena_release(scratch);
  arena_init(scratch, (size_t)1 << 22);
  m->arena = scratch;
  m->fuel = 100000000ULL;
}

int main(void) {
  static const char ALL_LAWS_OK[] =
    "def tComm : (a : U256) -> (b : U256) -> (w : U256AddFits a b) -> (v : U256AddFits b a) ->\n"
    "  Path U256 (u256Add a b w) (u256Add b a v) :=\n"
    "  fun (a : U256) => fun (b : U256) => fun (w : U256AddFits a b) => fun (v : U256AddFits b a) =>\n"
    "    u256AddComm a b w v\n"
    "def tAssoc : (a : U256) -> (b : U256) -> (c : U256) ->\n"
    "  (w1 : U256AddFits a b) -> (w2 : U256AddFits (u256Add a b w1) c) ->\n"
    "  (w3 : U256AddFits b c) -> (w4 : U256AddFits a (u256Add b c w3)) ->\n"
    "  Path U256 (u256Add (u256Add a b w1) c w2) (u256Add a (u256Add b c w3) w4) :=\n"
    "  fun (a : U256) => fun (b : U256) => fun (c : U256) =>\n"
    "  fun (w1 : U256AddFits a b) => fun (w2 : U256AddFits (u256Add a b w1) c) =>\n"
    "  fun (w3 : U256AddFits b c) => fun (w4 : U256AddFits a (u256Add b c w3)) =>\n"
    "    u256AddAssoc a b c w1 w2 w3 w4\n"
    "def tZero : (a : U256) -> (w : U256AddFits a 0u) -> Path U256 (u256Add a 0u w) a :=\n"
    "  fun (a : U256) => fun (w : U256AddFits a 0u) => u256AddZero a w\n"
    "def tCancel : (a : U256) -> (b : U256) -> (e : Path Flag (u256Le a b) flagYes) ->\n"
    "  (w : U256AddFits a (u256Sub b a)) -> Path U256 (u256Add a (u256Sub b a) w) b :=\n"
    "  fun (a : U256) => fun (b : U256) => fun (e : Path Flag (u256Le a b) flagYes) =>\n"
    "  fun (w : U256AddFits a (u256Sub b a)) => u256AddSubCancel a b e w\n"
    "def tMinSub : (a : U256) -> (b : U256) -> Path U256 (u256Min a b) (u256Sub a (u256Sub a b)) :=\n"
    "  fun (a : U256) => fun (b : U256) => u256MinSub a b\n"
    "def tMinComm : (a : U256) -> (b : U256) -> Path U256 (u256Min a b) (u256Min b a) :=\n"
    "  fun (a : U256) => fun (b : U256) => u256MinComm a b\n"
    "def tMinLeft : (a : U256) -> (b : U256) -> Path Flag (u256Le (u256Min a b) a) flagYes :=\n"
    "  fun (a : U256) => fun (b : U256) => u256MinLeft a b\n"
    "def tMono : (num : U256) -> (k1 : U256) -> (k2 : U256) -> (d : NonZero U256) ->\n"
    "  (e : Path Flag (u256Le k1 k2) flagYes) ->\n"
    "  (w1 : U256MulFits num k1) -> (w2 : U256MulFits num k2) ->\n"
    "  Path Flag (u256Le (u256Div (u256Mul num k1 w1) d) (u256Div (u256Mul num k2 w2) d)) flagYes :=\n"
    "  fun (num : U256) => fun (k1 : U256) => fun (k2 : U256) => fun (d : NonZero U256) =>\n"
    "  fun (e : Path Flag (u256Le k1 k2) flagYes) =>\n"
    "  fun (w1 : U256MulFits num k1) => fun (w2 : U256MulFits num k2) =>\n"
    "    u256MulDivMono num k1 k2 d e w1 w2\n";
  static const char BAD_END[] =
    "def bad : Path U256 (u256Add 2u 3u fits) 6u := u256AddComm 2u 3u fits fits\n";
  static const char BAD_PREMISE[] =
    "def bad : (a : U256) -> (b : U256) -> (e : Path Flag flagYes flagYes) ->\n"
    "  (w : U256AddFits a (u256Sub b a)) -> Path U256 (u256Add a (u256Sub b a) w) b :=\n"
    "  fun (a : U256) => fun (b : U256) => fun (e : Path Flag flagYes flagYes) =>\n"
    "  fun (w : U256AddFits a (u256Sub b a)) => u256AddSubCancel a b e w\n";
  static const char BAD_PREMISE_CLOSED[] =
    "def bad : Path U256 (u256Add 5u (u256Sub 2u 5u) fits) 2u := u256AddSubCancel 5u 2u refl fits\n";
  static const char BAD_ARITY[] =
    "def bad : U256 := u256AddComm 2u 3u\n";
  Arena base_arena;
  Arena scratch;
  TokenList toks = {0};
  DeclList decls = {0};
  Diag diag;
  Machine m;
  Core fits_c;
  Core flag_yes_c;
  Core refl_yes_c;
  Core zero_c;
  uint64_t law_checks[U256_LAW_TOTAL];
  uint64_t extra_checks = 0u;
  uint64_t total_checks = 0u;
  uint32_t i, j, k, l;
  int rc = 1;

  memset(law_checks, 0, sizeof law_checks);

  /* 1. Table count pin (assert-free). */
  if ((uint32_t)U256_LAW_COUNT != U256_LAW_TOTAL || (uint32_t)U256_LAW_COUNT != 8u) {
    fprintf(stderr, "FAIL lawtool: U256_LAW_COUNT=%u expected %u\n",
      (unsigned)U256_LAW_COUNT, (unsigned)U256_LAW_TOTAL);
    return 1;
  }
  extra_checks++;

  /* 2. Guest-mode checker tests (positive + negative). */
  if (!check_guest_source("all-laws-ok", ALL_LAWS_OK, NULL))
    return 1;
  extra_checks++;
  if (!check_guest_source("bad-end", BAD_END, "TYPE_MISMATCH"))
    return 1;
  extra_checks++;
  if (!check_guest_source("bad-premise", BAD_PREMISE, "TYPE_MISMATCH"))
    return 1;
  extra_checks++;
  if (!check_guest_source("bad-premise-closed", BAD_PREMISE_CLOSED, "PATH_END"))
    return 1;
  extra_checks++;
  if (!check_guest_source("bad-arity", BAD_ARITY, "TYPE_ARITY"))
    return 1;
  extra_checks++;

  /* Set up an empty guest Machine for direct eval_core grid tests. */
  arena_init(&base_arena, (size_t)1 << 20);
  arena_init(&scratch, (size_t)1 << 22);
  diag_init(&diag);
  if (!lex_source(&base_arena, "lawtool", "", 0u, &toks, &diag)
      || !parse_source(&base_arena, "lawtool", ORIGIN_PROGRAM, &toks, &decls, &diag)
      || !check_program(&base_arena, &decls, &m, &diag, CHECK_GUEST)) {
    fprintf(stderr, "FAIL lawtool: empty check_program failed\n");
    goto done;
  }
  m.arena = &scratch;

  /* 3. op_name checks for every law. */
  for (i = 0; i < U256_LAW_TOTAL; i++) {
    const char *nm = op_name(&m, OP_U256_LAW, i, 0u);
    if (nm == NULL || strcmp(nm, EXPECTED_NAMES[i]) != 0) {
      fprintf(stderr, "FAIL lawtool: op_name(%u) = %s, want %s\n",
        i, nm == NULL ? "(null)" : nm, EXPECTED_NAMES[i]);
      goto done;
    }
    extra_checks++;
  }

  fits_c = make_op_core(OP_FITS, 0u, NULL, 0u);
  flag_yes_c = make_op_core(OP_FLAG_YES, 0u, NULL, 0u);
  refl_yes_c = make_refl_yes_core(&flag_yes_c);
  zero_c = make_word_core(&GRID[0]);

  /* 4. Law 0: u256AddComm grid (10x10). */
  reset_scratch(&m, &scratch);
  for (i = 0; i < GRID_LEN; i++) {
    for (j = 0; j < GRID_LEN; j++) {
      Core ca = make_word_core(&GRID[i]);
      Core cb = make_word_core(&GRID[j]);
      const Core *law_args[4] = {&ca, &cb, &fits_c, &fits_c};
      const Core *lhs_args[3] = {&ca, &cb, &fits_c};
      const Core *rhs_args[3] = {&cb, &ca, &fits_c};
      Core law_c = make_op_core(OP_U256_LAW, U256_ADD_COMM, law_args, 4u);
      Core lhs_c = make_op_core(OP_U256_ADD, 0u, lhs_args, 3u);
      Core rhs_c = make_op_core(OP_U256_ADD, 0u, rhs_args, 3u);
      U256 sum;
      if (u256_add(&sum, &GRID[i], &GRID[j])) {
        if (!check_law_eval(&m, "u256AddComm", &law_c, &lhs_c, &rhs_c))
          goto done;
      } else {
        if (!check_law_stuck(&m, "u256AddComm-overflow", U256_ADD_COMM, NULL, &law_c))
          goto done;
      }
      law_checks[U256_ADD_COMM]++;
    }
  }

  /* 5. Law 1: u256AddAssoc grid (10x10x10, fitting triples). */
  for (i = 0; i < GRID_LEN; i++) {
    reset_scratch(&m, &scratch);
    for (j = 0; j < GRID_LEN; j++) {
      U256 ab;
      if (!u256_add(&ab, &GRID[i], &GRID[j]))
        continue;
      for (k = 0; k < GRID_LEN; k++) {
        U256 abc, bc, a_bc;
        Core ca, cb, cc;
        const Core *law_args[7];
        const Core *ab_args[3];
        const Core *bc_args[3];
        const Core *lhs_args[3];
        const Core *rhs_args[3];
        Core ab_c, bc_c, law_c, lhs_c, rhs_c;
        if (!u256_add(&abc, &ab, &GRID[k])
            || !u256_add(&bc, &GRID[j], &GRID[k])
            || !u256_add(&a_bc, &GRID[i], &bc))
          continue;
        ca = make_word_core(&GRID[i]);
        cb = make_word_core(&GRID[j]);
        cc = make_word_core(&GRID[k]);
        law_args[0] = &ca; law_args[1] = &cb; law_args[2] = &cc;
        law_args[3] = &fits_c; law_args[4] = &fits_c;
        law_args[5] = &fits_c; law_args[6] = &fits_c;
        ab_args[0] = &ca; ab_args[1] = &cb; ab_args[2] = &fits_c;
        ab_c = make_op_core(OP_U256_ADD, 0u, ab_args, 3u);
        lhs_args[0] = &ab_c; lhs_args[1] = &cc; lhs_args[2] = &fits_c;
        lhs_c = make_op_core(OP_U256_ADD, 0u, lhs_args, 3u);
        bc_args[0] = &cb; bc_args[1] = &cc; bc_args[2] = &fits_c;
        bc_c = make_op_core(OP_U256_ADD, 0u, bc_args, 3u);
        rhs_args[0] = &ca; rhs_args[1] = &bc_c; rhs_args[2] = &fits_c;
        rhs_c = make_op_core(OP_U256_ADD, 0u, rhs_args, 3u);
        law_c = make_op_core(OP_U256_LAW, U256_ADD_ASSOC, law_args, 7u);
        if (!check_law_eval(&m, "u256AddAssoc", &law_c, &lhs_c, &rhs_c))
          goto done;
        law_checks[U256_ADD_ASSOC]++;
      }
    }
  }

  /* 6. Law 2: u256AddZero grid (10). */
  reset_scratch(&m, &scratch);
  for (i = 0; i < GRID_LEN; i++) {
    Core ca = make_word_core(&GRID[i]);
    const Core *law_args[2] = {&ca, &fits_c};
    const Core *lhs_args[3] = {&ca, &zero_c, &fits_c};
    Core law_c = make_op_core(OP_U256_LAW, U256_ADD_ZERO, law_args, 2u);
    Core lhs_c = make_op_core(OP_U256_ADD, 0u, lhs_args, 3u);
    if (!check_law_eval(&m, "u256AddZero", &law_c, &lhs_c, &ca))
      goto done;
    law_checks[U256_ADD_ZERO]++;
  }

  /* 7. Law 3: u256AddSubCancel grid (10x10; a <= b reduces, a > b stays stuck). */
  reset_scratch(&m, &scratch);
  for (i = 0; i < GRID_LEN; i++) {
    for (j = 0; j < GRID_LEN; j++) {
      Core ca = make_word_core(&GRID[i]);
      Core cb = make_word_core(&GRID[j]);
      const Core *law_args[4] = {&ca, &cb, &refl_yes_c, &fits_c};
      const Core *sub_args[2] = {&cb, &ca};
      Core sub_c = make_op_core(OP_U256_SUB, 0u, sub_args, 2u);
      const Core *lhs_args[3] = {&ca, &sub_c, &fits_c};
      Core lhs_c = make_op_core(OP_U256_ADD, 0u, lhs_args, 3u);
      Core law_c = make_op_core(OP_U256_LAW, U256_ADD_SUB_CANCEL, law_args, 4u);
      if (u256_cmp(&GRID[i], &GRID[j]) <= 0) {
        if (!check_law_eval(&m, "u256AddSubCancel", &law_c, &lhs_c, &cb))
          goto done;
      } else {
        if (!check_law_stuck(&m, "u256AddSubCancel-gt", U256_ADD_SUB_CANCEL, NULL, &law_c))
          goto done;
      }
      law_checks[U256_ADD_SUB_CANCEL]++;
    }
  }

  /* 8. Law 4: u256MinSub grid (10x10). */
  reset_scratch(&m, &scratch);
  for (i = 0; i < GRID_LEN; i++) {
    for (j = 0; j < GRID_LEN; j++) {
      Core ca = make_word_core(&GRID[i]);
      Core cb = make_word_core(&GRID[j]);
      const Core *law_args[2] = {&ca, &cb};
      const Core *sub1_args[2] = {&ca, &cb};
      Core sub1_c = make_op_core(OP_U256_SUB, 0u, sub1_args, 2u);
      const Core *sub2_args[2] = {&ca, &sub1_c};
      Core lhs_c = make_op_core(OP_U256_MIN, 0u, law_args, 2u);
      Core rhs_c = make_op_core(OP_U256_SUB, 0u, sub2_args, 2u);
      Core law_c = make_op_core(OP_U256_LAW, U256_MIN_SUB, law_args, 2u);
      if (!check_law_eval(&m, "u256MinSub", &law_c, &lhs_c, &rhs_c))
        goto done;
      law_checks[U256_MIN_SUB]++;
    }
  }

  /* 9. Law 5: u256MinComm grid (10x10). */
  reset_scratch(&m, &scratch);
  for (i = 0; i < GRID_LEN; i++) {
    for (j = 0; j < GRID_LEN; j++) {
      Core ca = make_word_core(&GRID[i]);
      Core cb = make_word_core(&GRID[j]);
      const Core *ab_args[2] = {&ca, &cb};
      const Core *ba_args[2] = {&cb, &ca};
      Core lhs_c = make_op_core(OP_U256_MIN, 0u, ab_args, 2u);
      Core rhs_c = make_op_core(OP_U256_MIN, 0u, ba_args, 2u);
      Core law_c = make_op_core(OP_U256_LAW, U256_MIN_COMM, ab_args, 2u);
      if (!check_law_eval(&m, "u256MinComm", &law_c, &lhs_c, &rhs_c))
        goto done;
      law_checks[U256_MIN_COMM]++;
    }
  }

  /* 10. Law 6: u256MinLeft grid (10x10). */
  reset_scratch(&m, &scratch);
  for (i = 0; i < GRID_LEN; i++) {
    for (j = 0; j < GRID_LEN; j++) {
      Core ca = make_word_core(&GRID[i]);
      Core cb = make_word_core(&GRID[j]);
      const Core *ab_args[2] = {&ca, &cb};
      Core mn_c = make_op_core(OP_U256_MIN, 0u, ab_args, 2u);
      const Core *le_args[2] = {&mn_c, &ca};
      Core lhs_c = make_op_core(OP_U256_LE, 0u, le_args, 2u);
      Core law_c = make_op_core(OP_U256_LAW, U256_MIN_LEFT, ab_args, 2u);
      if (!check_law_eval(&m, "u256MinLeft", &law_c, &lhs_c, &flag_yes_c))
        goto done;
      law_checks[U256_MIN_LEFT]++;
    }
  }

  /* 11. Law 7: u256MulDivMono grid (10x10x10x10; valid quadruples + stuck guards). */
  for (i = 0; i < GRID_LEN; i++) {
    reset_scratch(&m, &scratch);
    for (j = 0; j < GRID_LEN; j++) {
      U256 p1;
      if (!u256_mul(&p1, &GRID[i], &GRID[j]))
        continue;
      for (k = 0; k < GRID_LEN; k++) {
        U256 p2;
        if (u256_cmp(&GRID[j], &GRID[k]) > 0)
          continue;
        if (!u256_mul(&p2, &GRID[i], &GRID[k]))
          continue;
        for (l = 1u; l < GRID_LEN; l++) {
          Core cn = make_word_core(&GRID[i]);
          Core ck1 = make_word_core(&GRID[j]);
          Core ck2 = make_word_core(&GRID[k]);
          Core cd = make_word_core(&GRID[l]);
          const Core *law_args[7] = {&cn, &ck1, &ck2, &cd, &refl_yes_c, &fits_c, &fits_c};
          const Core *m1_args[3] = {&cn, &ck1, &fits_c};
          const Core *m2_args[3] = {&cn, &ck2, &fits_c};
          Core m1_c = make_op_core(OP_U256_MUL, 0u, m1_args, 3u);
          Core m2_c = make_op_core(OP_U256_MUL, 0u, m2_args, 3u);
          const Core *d1_args[2] = {&m1_c, &cd};
          const Core *d2_args[2] = {&m2_c, &cd};
          Core d1_c = make_op_core(OP_U256_DIV, 0u, d1_args, 2u);
          Core d2_c = make_op_core(OP_U256_DIV, 0u, d2_args, 2u);
          const Core *le_args[2] = {&d1_c, &d2_c};
          Core lhs_c = make_op_core(OP_U256_LE, 0u, le_args, 2u);
          Core law_c = make_op_core(OP_U256_LAW, U256_MUL_DIV_MONO, law_args, 7u);
          if (!check_law_eval(&m, "u256MulDivMono", &law_c, &lhs_c, &flag_yes_c))
            goto done;
          law_checks[U256_MUL_DIV_MONO]++;
        }
      }
    }
  }
  /* Stuck guards for Law 7: d == 0, k1 > k2 (even at num == 0), overflow. */
  reset_scratch(&m, &scratch);
  {
    Core c0 = make_word_core(&GRID[0]);
    Core c1 = make_word_core(&GRID[1]);
    Core c2 = make_word_core(&GRID[2]);
    Core c3 = make_word_core(&GRID[3]);
    Core cmax = make_word_core(&GRID[9]);
    const Core *zero_d_args[7] = {&c2, &c1, &c2, &c0, &refl_yes_c, &fits_c, &fits_c};
    const Core *bad_ord_args[7] = {&c0, &c3, &c1, &c1, &refl_yes_c, &fits_c, &fits_c};
    const Core *ovf_args[7] = {&cmax, &c2, &c3, &c1, &refl_yes_c, &fits_c, &fits_c};
    Core c_zero_d = make_op_core(OP_U256_LAW, U256_MUL_DIV_MONO, zero_d_args, 7u);
    Core c_bad_ord = make_op_core(OP_U256_LAW, U256_MUL_DIV_MONO, bad_ord_args, 7u);
    Core c_ovf = make_op_core(OP_U256_LAW, U256_MUL_DIV_MONO, ovf_args, 7u);
    if (!check_law_stuck(&m, "u256MulDivMono-zero-d", U256_MUL_DIV_MONO, NULL, &c_zero_d))
      goto done;
    law_checks[U256_MUL_DIV_MONO]++;
    if (!check_law_stuck(&m, "u256MulDivMono-k1-gt-k2", U256_MUL_DIV_MONO, NULL, &c_bad_ord))
      goto done;
    law_checks[U256_MUL_DIV_MONO]++;
    if (!check_law_stuck(&m, "u256MulDivMono-overflow", U256_MUL_DIV_MONO, NULL, &c_ovf))
      goto done;
    law_checks[U256_MUL_DIV_MONO]++;
  }

  /* 12. Neutral U256 arg, neutral fits arg, quote, and conv distinctness. */
  reset_scratch(&m, &scratch);
  {
    const Env *env1 = env_push(&m, NULL, val_var(&m, 0u));
    const Env *env2 = env_push(&m, env1, val_var(&m, 1u));
    Core vx = make_var_core(0u);
    Core vy = make_var_core(1u);
    Core c1 = make_word_core(&GRID[1]);
    Core c2 = make_word_core(&GRID[2]);
    Core c3 = make_word_core(&GRID[3]);
    const Core *n0[4] = {&vx, &c1, &fits_c, &fits_c};
    const Core *n1[7] = {&vx, &c1, &c2, &fits_c, &fits_c, &fits_c, &fits_c};
    const Core *n2[2] = {&vx, &fits_c};
    const Core *n3[4] = {&vx, &c2, &refl_yes_c, &fits_c};
    const Core *n4[2] = {&vx, &vy};
    const Core *n5[2] = {&vx, &vy};
    const Core *n6[2] = {&vx, &c1};
    const Core *n7[7] = {&vx, &c1, &c2, &c1, &refl_yes_c, &fits_c, &fits_c};
    Core nc[U256_LAW_TOTAL];
    const Value *sv[U256_LAW_TOTAL];

    nc[U256_ADD_COMM] = make_op_core(OP_U256_LAW, U256_ADD_COMM, n0, 4u);
    nc[U256_ADD_ASSOC] = make_op_core(OP_U256_LAW, U256_ADD_ASSOC, n1, 7u);
    nc[U256_ADD_ZERO] = make_op_core(OP_U256_LAW, U256_ADD_ZERO, n2, 2u);
    nc[U256_ADD_SUB_CANCEL] = make_op_core(OP_U256_LAW, U256_ADD_SUB_CANCEL, n3, 4u);
    nc[U256_MIN_SUB] = make_op_core(OP_U256_LAW, U256_MIN_SUB, n4, 2u);
    nc[U256_MIN_COMM] = make_op_core(OP_U256_LAW, U256_MIN_COMM, n5, 2u);
    nc[U256_MIN_LEFT] = make_op_core(OP_U256_LAW, U256_MIN_LEFT, n6, 2u);
    nc[U256_MUL_DIV_MONO] = make_op_core(OP_U256_LAW, U256_MUL_DIV_MONO, n7, 7u);

    for (i = 0; i < U256_LAW_TOTAL; i++) {
      const Core *q;
      if (!check_law_stuck(&m, EXPECTED_NAMES[i], (U256Law)i, env2, &nc[i]))
        goto done;
      sv[i] = eval_core(&m, env2, &nc[i]);
      extra_checks++;
      q = quote_value(&m, 2u, sv[i]);
      if (q == NULL || q->kind != CORE_OP || q->op != OP_U256_LAW || q->inst != i) {
        fprintf(stderr, "FAIL lawtool: quote_value lost OP_U256_LAW inst %u\n", i);
        goto done;
      }
      extra_checks++;
    }

    /* Two distinct stuck laws at identical args must NOT convert. */
    if (conv_values(&m, 2u, sv[U256_MIN_SUB], sv[U256_MIN_COMM])) {
      fprintf(stderr, "FAIL lawtool: distinct laws u256MinSub and u256MinComm converted\n");
      goto done;
    }
    extra_checks++;
    if (!conv_values(&m, 2u, sv[U256_MIN_SUB], sv[U256_MIN_SUB])) {
      fprintf(stderr, "FAIL lawtool: u256MinSub failed reflexivity in conv_values\n");
      goto done;
    }
    extra_checks++;

    /* Neutral fits evidence at closed U256 words must stay VAL_STUCK. */
    {
      const Core *f0[4] = {&c1, &c2, &vx, &fits_c};
      const Core *f1[7] = {&c1, &c2, &c3, &fits_c, &vx, &fits_c, &fits_c};
      const Core *f2[2] = {&c2, &vx};
      const Core *f3[4] = {&c1, &c3, &refl_yes_c, &vx};
      const Core *f7[7] = {&c2, &c1, &c2, &c1, &refl_yes_c, &vx, &fits_c};
      Core fc0 = make_op_core(OP_U256_LAW, U256_ADD_COMM, f0, 4u);
      Core fc1 = make_op_core(OP_U256_LAW, U256_ADD_ASSOC, f1, 7u);
      Core fc2 = make_op_core(OP_U256_LAW, U256_ADD_ZERO, f2, 2u);
      Core fc3 = make_op_core(OP_U256_LAW, U256_ADD_SUB_CANCEL, f3, 4u);
      Core fc7 = make_op_core(OP_U256_LAW, U256_MUL_DIV_MONO, f7, 7u);
      if (!check_law_stuck(&m, "neutral-fits-addComm", U256_ADD_COMM, env1, &fc0)
          || !check_law_stuck(&m, "neutral-fits-addAssoc", U256_ADD_ASSOC, env1, &fc1)
          || !check_law_stuck(&m, "neutral-fits-addZero", U256_ADD_ZERO, env1, &fc2)
          || !check_law_stuck(&m, "neutral-fits-cancel", U256_ADD_SUB_CANCEL, env1, &fc3)
          || !check_law_stuck(&m, "neutral-fits-mono", U256_MUL_DIV_MONO, env1, &fc7))
        goto done;
      extra_checks += 5u;
    }
  }

  /* 13. Pin every per-law check count and total check count. */
  total_checks = extra_checks;
  for (i = 0; i < U256_LAW_TOTAL; i++) {
    total_checks += law_checks[i];
    if (law_checks[i] != EXPECTED_LAW_CHECKS[i]) {
      fprintf(stderr, "FAIL lawtool: %s ran %llu checks, expected %llu\n",
        EXPECTED_NAMES[i],
        (unsigned long long)law_checks[i],
        (unsigned long long)EXPECTED_LAW_CHECKS[i]);
      goto done;
    }
  }
  if (extra_checks != EXPECTED_EXTRA_CHECKS || total_checks != EXPECTED_TOTAL_CHECKS) {
    fprintf(stderr, "FAIL lawtool: extra=%llu (want %llu), total=%llu (want %llu)\n",
      (unsigned long long)extra_checks, (unsigned long long)EXPECTED_EXTRA_CHECKS,
      (unsigned long long)total_checks, (unsigned long long)EXPECTED_TOTAL_CHECKS);
    goto done;
  }

  printf("u256 law grid: %llu checks passed\n", (unsigned long long)total_checks);
  rc = 0;

done:
  arena_release(&scratch);
  arena_release(&base_arena);
  return rc;
}
