/* Constraint IR check tool (S6b U5). It builds one synthetic BN254 PLONKish
 * circuit and one synthetic Goldilocks AIR circuit in C, runs cir_check on
 * each circuit, and then runs cir_check on 8 faults. Each fault must be
 * refused with CIRCUIT_UNSAT and the expected text. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "air.h"
#include "base/field.h"
#include "cir.h"
#include "front/check.h"
#include "front/front.h"
#include "plonkish.h"

#define P_ROWS 16u
#define A_ROWS 4u
#define QUERY(KIND, COL, ROT) {.kind = CIR_EXPR_QUERY, .col_kind = (KIND), .col = (COL), .rot = (ROT)}
#define UNARY(KIND, A) {.kind = (KIND), .a = (A)}
#define BINARY(KIND, A, B) {.kind = (KIND), .a = (A), .b = (B)}

/* PLONKish circuit: advice a, b, c; fixed q_mul, q_wrap, t; instance pub.
 * Gate mul: q_mul * (a * b - c). Gate wrap: q_wrap * (a[next] - c). q_wrap
 * is set on the last row only, so the gate reads a on row 0. Copy: c on
 * row 1 equals pub on row 0. Lookup range: each b value is a t value. */
static const CirExpr P_A = QUERY(CIR_COL_ADVICE, 0u, 0);
static const CirExpr P_B = QUERY(CIR_COL_ADVICE, 1u, 0);
static const CirExpr P_C = QUERY(CIR_COL_ADVICE, 2u, 0);
static const CirExpr P_A_NEXT = QUERY(CIR_COL_ADVICE, 0u, 1);
static const CirExpr P_Q_MUL = QUERY(CIR_COL_FIXED, 0u, 0);
static const CirExpr P_Q_WRAP = QUERY(CIR_COL_FIXED, 1u, 0);
static const CirExpr P_T = QUERY(CIR_COL_FIXED, 2u, 0);
static const CirExpr P_NEG_C = UNARY(CIR_EXPR_NEG, &P_C);
static const CirExpr P_AB = BINARY(CIR_EXPR_MUL, &P_A, &P_B);
static const CirExpr P_AB_C = BINARY(CIR_EXPR_ADD, &P_AB, &P_NEG_C);
static const CirExpr P_MUL = BINARY(CIR_EXPR_MUL, &P_Q_MUL, &P_AB_C);
static const CirExpr P_NEXT_C = BINARY(CIR_EXPR_ADD, &P_A_NEXT, &P_NEG_C);
static const CirExpr P_WRAP = BINARY(CIR_EXPR_MUL, &P_Q_WRAP, &P_NEXT_C);
static const CirExpr *const P_MUL_POLYS[] = {&P_MUL};
static const CirExpr *const P_WRAP_POLYS[] = {&P_WRAP};
static const CirGate P_GATES[] = {{"mul", P_MUL_POLYS, 1u}, {"wrap", P_WRAP_POLYS, 1u}};
static const CirCopy P_COPIES[] = {{{CIR_COL_ADVICE, 2u, 1u}, {CIR_COL_INSTANCE, 0u, 0u}}};
static const CirExpr *const P_LOOKUP_IN[] = {&P_B};
static const CirExpr *const P_LOOKUP_TABLE[] = {&P_T};
static const CirLookup P_LOOKUPS[] = {{"range", P_LOOKUP_IN, P_LOOKUP_TABLE, 1u}};
static const char *const P_ADVICE_NAMES[] = {"a", "b", "c"};
static const char *const P_FIXED_NAMES[] = {"q_mul", "q_wrap", "t"};
static CirVal p_advice[3][P_ROWS];
static CirVal p_fixed[3][P_ROWS];
static CirVal p_instance[1][P_ROWS];
static CirVal *p_advice_cols[] = {p_advice[0], p_advice[1], p_advice[2]};
static CirVal *p_fixed_cols[] = {p_fixed[0], p_fixed[1], p_fixed[2]};
static CirVal *p_instance_cols[] = {p_instance[0]};

/* AIR circuit: trace x = 1, 2, 4, 8; periodic s = 1, 1, 1, 0; pub = 8.
 * Transition step: s * (x[next] - (x + x)). Boundaries: x on row 0 is 1,
 * and x on row 3 is the public value 0. */
static const CirExpr A_X = QUERY(CIR_COL_ADVICE, 0u, 0);
static const CirExpr A_X_NEXT = QUERY(CIR_COL_ADVICE, 0u, 1);
static const CirExpr A_S = QUERY(CIR_COL_FIXED, 0u, 0);
static const CirExpr A_2X = BINARY(CIR_EXPR_ADD, &A_X, &A_X);
static const CirExpr A_NEG_2X = UNARY(CIR_EXPR_NEG, &A_2X);
static const CirExpr A_DIFF = BINARY(CIR_EXPR_ADD, &A_X_NEXT, &A_NEG_2X);
static const CirExpr A_STEP = BINARY(CIR_EXPR_MUL, &A_S, &A_DIFF);
static const CirExpr *const A_STEP_POLYS[] = {&A_STEP};
static const CirGate A_GATES[] = {{"step", A_STEP_POLYS, 1u}};
static const char *const A_ADVICE_NAMES[] = {"x"};
static const char *const A_FIXED_NAMES[] = {"s"};
static CirVal a_advice[1][A_ROWS];
static CirVal a_fixed[1][A_ROWS];
static CirVal a_instance[1][A_ROWS];
static CirVal *a_advice_cols[] = {a_advice[0]};
static CirVal *a_fixed_cols[] = {a_fixed[0]};
static CirVal *a_instance_cols[] = {a_instance[0]};
static CirBoundary a_boundaries[2];

static unsigned failures;
static unsigned synth_rows;
static unsigned unsat_rows;

static CirVal bn(uint64_t x) {
  return cir_val_u64(CIR_FIELD_BN254, x);
}

static CirVal gl(uint64_t x) {
  return cir_val_u64(CIR_FIELD_GOLDILOCKS, x);
}

/* Writes the satisfied PLONKish witness and circuit again. */
static void plonkish_build(CirCircuit *c) {
  uint32_t i;
  memset(p_advice, 0, sizeof p_advice);
  memset(p_fixed, 0, sizeof p_fixed);
  memset(p_instance, 0, sizeof p_instance);
  p_advice[0][0] = bn(7u);
  for (i = 1u; i <= 3u; i++) {
    p_advice[0][i] = bn(i + 2u);
    p_advice[1][i] = bn(3u);
    p_advice[2][i] = bn(3u * (i + 2u));
    p_fixed[0][i] = cir_val_one();
  }
  p_advice[2][P_ROWS - 1u] = bn(7u);
  p_fixed[1][P_ROWS - 1u] = cir_val_one();
  p_fixed[2][1] = bn(3u);
  p_instance[0][0] = bn(9u);
  memset(c, 0, sizeof *c);
  c->name = "synth-plonkish";
  c->field = CIR_FIELD_BN254;
  c->mode = CIR_MODE_PLONKISH;
  c->k = 4u;
  c->rows = P_ROWS;
  c->used_rows = 4u;
  c->advice_count = 3u;
  c->fixed_count = 3u;
  c->instance_count = 1u;
  c->public_count = 1u;
  c->advice = p_advice_cols;
  c->fixed = p_fixed_cols;
  c->instance = p_instance_cols;
  c->advice_names = P_ADVICE_NAMES;
  c->fixed_names = P_FIXED_NAMES;
  c->gates = P_GATES;
  c->gate_count = 2u;
  c->copies = P_COPIES;
  c->copy_count = 1u;
  c->lookups = P_LOOKUPS;
  c->lookup_count = 1u;
}

/* Writes the satisfied AIR trace and circuit again. */
static void air_build(CirCircuit *c) {
  uint32_t i;
  memset(a_advice, 0, sizeof a_advice);
  memset(a_fixed, 0, sizeof a_fixed);
  memset(a_instance, 0, sizeof a_instance);
  memset(a_boundaries, 0, sizeof a_boundaries);
  for (i = 0u; i < A_ROWS; i++)
    a_advice[0][i] = gl((uint64_t)1u << i);
  for (i = 0u; i + 1u < A_ROWS; i++)
    a_fixed[0][i] = cir_val_one();
  a_instance[0][0] = gl(8u);
  a_boundaries[0].val = gl(1u);
  a_boundaries[1].row = A_ROWS - 1u;
  a_boundaries[1].is_pub = 1;
  memset(c, 0, sizeof *c);
  c->name = "synth-air";
  c->field = CIR_FIELD_GOLDILOCKS;
  c->mode = CIR_MODE_AIR;
  c->k = 2u;
  c->rows = A_ROWS;
  c->used_rows = A_ROWS;
  c->advice_count = 1u;
  c->fixed_count = 1u;
  c->instance_count = 1u;
  c->public_count = 1u;
  c->advice = a_advice_cols;
  c->fixed = a_fixed_cols;
  c->instance = a_instance_cols;
  c->advice_names = A_ADVICE_NAMES;
  c->fixed_names = A_FIXED_NAMES;
  c->gates = A_GATES;
  c->gate_count = 1u;
  c->boundaries = a_boundaries;
  c->boundary_count = 2u;
}

static void expect_sat(const CirCircuit *c) {
  Diag diag;
  diag_init(&diag);
  if (!cir_check(c, &diag)) {
    printf("FAIL %s: cir_check refused a satisfied circuit: %s\n", c->name, diag.msg);
    failures++;
  }
}

static void expect_unsat(const char *row, const CirCircuit *c, const char *text) {
  Diag diag;
  diag_init(&diag);
  synth_rows++;
  if (cir_check(c, &diag)) {
    printf("FAIL %s: cir_check accepted the fault\n", row);
    failures++;
    return;
  }
  if (!diag.set || strcmp(diag.code, "CIRCUIT_UNSAT") != 0 || strstr(diag.msg, text) == NULL) {
    printf("FAIL %s: want CIRCUIT_UNSAT with \"%s\", got %s: %s\n", row, text, diag.set ? diag.code : "no code", diag.msg);
    failures++;
  }
}

static unsigned json_rows;

/* Runs one JSON printer on C and checks the top-level key and two metadata
 * texts of the output (S6b U6). */
static void expect_json(CirCircuit *c, int plonkish, const char *key, const char *meta, const char *extra) {
  static char json[65536];
  const char *texts[3];
  CirProgram prog;
  Diag diag;
  FILE *out = tmpfile();
  size_t size, i;
  int written;
  texts[0] = key;
  texts[1] = meta;
  texts[2] = extra;
  diag_init(&diag);
  prog.field = c->field;
  prog.mode = c->mode;
  prog.circuits = c;
  prog.circuit_count = 1u;
  if (out == NULL) {
    printf("FAIL %s: no tmpfile for the printer\n", c->name);
    failures++;
    return;
  }
  written = plonkish ? plonkish_write(&prog, out, &diag) : air_write(&prog, out, &diag);
  rewind(out);
  size = fread(json, 1, sizeof json - 1u, out);
  json[size] = '\0';
  fclose(out);
  if (!written) {
    printf("FAIL %s: the printer refused the circuit: %s\n", c->name, diag.msg);
    failures++;
    return;
  }
  for (i = 0; i < 3u; i++) {
    if (strstr(json, texts[i]) == NULL) {
      printf("FAIL %s: the JSON has no %s\n", c->name, texts[i]);
      failures++;
    }
  }
  json_rows++;
}

/* ---- E-4 rows on lowered circuits (S6b U11) ---- */

static const char *const BN_SRC =
    "def r : F BN254 -> F BN254 -> Type 0 := fun (p : F BN254) => fun (w : F BN254) => Path (F BN254) (fMul BN254 w w) p\n"
    "def pr : Proof := zkProve (F BN254) (F BN254) r (mkStmt (F BN254) 9) (mkWitness (F BN254) 3) refl\n";
static const char *const GL_SRC =
    "def r : F Goldilocks -> U32 -> Type 0 := fun (p : F Goldilocks) => fun (w : U32) => Path (F Goldilocks) (fFromU64 Goldilocks (u32ToU64 w)) p\n"
    "def pr : Proof := zkProve (F Goldilocks) U32 r (mkStmt (F Goldilocks) 7) (mkWitness U32 7) refl\n";

/* Loads SRC and checks it as a guest program into M. */
static int load_prog(Arena *a, const char *src, Machine *m, Diag *d) {
  DeclList decls;
  return front_load(a, "cirtool.lang", src, strlen(src), &decls, d) && check_program(a, &decls, m, d, CHECK_GUEST);
}

/* Counts one E-4 row: cir_check must refuse C with CIRCUIT_UNSAT. */
static void want_unsat(const CirCircuit *c, const char *label) {
  Diag d;
  diag_init(&d);
  unsat_rows++;
  if (cir_check(c, &d)) {
    printf("FAIL %s: expected CIRCUIT_UNSAT, got ok\n", label);
    failures++;
    return;
  }
  if (!d.set || strcmp(d.code, "CIRCUIT_UNSAT") != 0) {
    printf("FAIL %s: expected CIRCUIT_UNSAT, got %s\n", label, d.set ? d.code : "no code");
    failures++;
    return;
  }
  printf("ok %s: %s\n", label, d.code);
}

/* Lowers one BN254 PLONKish circuit and one Goldilocks AIR circuit from the
 * embedded sources, applies 4 faults to each, and wants CIRCUIT_UNSAT from
 * cir_check for each of the 8 rows. */
static void lowered_rows(void) {
  Arena a;
  Diag d;
  Machine m;
  CirProgram cp;
  CirVal saved;

  arena_init(&a, 1u << 26);
  diag_init(&d);
  if (!load_prog(&a, BN_SRC, &m, &d) || !circuit_lower_program(&m, CIR_MODE_PLONKISH, &cp) || cp.circuit_count != 1u ||
      cp.circuits[0].advice_count <= 2u || cp.circuits[0].rows <= 2u || cp.circuits[0].instance_count == 0u) {
    printf("FAIL bn load: %s\n", d.set ? d.msg : "the circuit shape is not the expected one");
    failures++;
    arena_release(&a);
    return;
  }

  /* 1. Fault in advice c on the mul row: the arithmetic gate fails. */
  saved = cp.circuits[0].advice[2][2];
  cp.circuits[0].advice[2][2] = bn(10u);
  want_unsat(&cp.circuits[0], "bn-gate-arith");
  cp.circuits[0].advice[2][2] = saved;

  /* 2. Fault in instance[0][0]: the public-to-instance copy fails. */
  saved = cp.circuits[0].instance[0][0];
  cp.circuits[0].instance[0][0] = bn(10u);
  want_unsat(&cp.circuits[0], "bn-copy");
  cp.circuits[0].instance[0][0] = saved;

  /* 3. BN254 word that is not canonical (>= r). */
  saved = cp.circuits[0].advice[0][0];
  cp.circuits[0].advice[0][0].w[3] = 0xffffffffffffffffULL;
  want_unsat(&cp.circuits[0], "bn-noncanonical");
  cp.circuits[0].advice[0][0] = saved;

  /* 4. Synthetic lookup of advice column 0 in the table {0}: it fails. */
  {
    CirExpr in_e, tab_e;
    const CirExpr *ins[1], *tabs[1];
    CirLookup lk;
    memset(&in_e, 0, sizeof in_e);
    in_e.kind = CIR_EXPR_QUERY;
    in_e.col_kind = CIR_COL_ADVICE;
    in_e.col = 0u;
    memset(&tab_e, 0, sizeof tab_e);
    tab_e.kind = CIR_EXPR_CONST;
    tab_e.val = bn(0u);
    ins[0] = &in_e;
    tabs[0] = &tab_e;
    lk.name = "test_lk";
    lk.inputs = ins;
    lk.tables = tabs;
    lk.width = 1u;
    cp.circuits[0].lookups = &lk;
    cp.circuits[0].lookup_count = 1u;
    want_unsat(&cp.circuits[0], "bn-lookup");
    cp.circuits[0].lookups = NULL;
    cp.circuits[0].lookup_count = 0u;
  }

  /* 5-8. Goldilocks AIR: boundary, hold transition, range bit, and a word
   * that is not canonical. */
  diag_init(&d);
  if (!load_prog(&a, GL_SRC, &m, &d) || !circuit_lower_program(&m, CIR_MODE_AIR, &cp) || cp.circuit_count != 1u ||
      cp.circuits[0].advice_count <= 2u || cp.circuits[0].rows <= 31u || cp.circuits[0].instance_count == 0u) {
    printf("FAIL gl load: %s\n", d.set ? d.msg : "the circuit shape is not the expected one");
    failures++;
    arena_release(&a);
    return;
  }

  saved = cp.circuits[0].instance[0][0];
  cp.circuits[0].instance[0][0] = gl(8u);
  want_unsat(&cp.circuits[0], "gl-boundary");
  cp.circuits[0].instance[0][0] = saved;

  saved = cp.circuits[0].advice[1][5];
  cp.circuits[0].advice[1][5] = gl(8u);
  want_unsat(&cp.circuits[0], "gl-hold-transition");
  cp.circuits[0].advice[1][5] = saved;

  saved = cp.circuits[0].advice[2][31];
  cp.circuits[0].advice[2][31] = gl(2u);
  want_unsat(&cp.circuits[0], "gl-bit-gate");
  cp.circuits[0].advice[2][31] = saved;

  saved = cp.circuits[0].advice[0][0];
  cp.circuits[0].advice[0][0].w[0] = 0xffffffff00000001ULL;
  want_unsat(&cp.circuits[0], "gl-noncanonical");
  cp.circuits[0].advice[0][0] = saved;

  arena_release(&a);
}

int main(void) {
  /* The BN254 scalar modulus r, low word first: the smallest value that is
   * not canonical. */
  static const CirVal BN254_R = {{0x43e1f593f0000001ULL, 0x2833e84879b97091ULL, 0xb85045b68181585dULL, 0x30644e72e131a029ULL}};
  CirCircuit c;
  plonkish_build(&c);
  expect_sat(&c);
  air_build(&c);
  expect_sat(&c);

  plonkish_build(&c);
  p_advice[2][2] = bn(13u);
  expect_unsat("gate", &c, "gate mul poly 0 fails on row 2");
  plonkish_build(&c);
  p_instance[0][0] = bn(10u);
  expect_unsat("copy", &c, "copy 0 does not hold");
  plonkish_build(&c);
  p_fixed[2][1] = bn(4u);
  expect_unsat("lookup", &c, "lookup range fails on row 1");
  air_build(&c);
  a_boundaries[0].val = gl(2u);
  expect_unsat("boundary", &c, "boundary 0 at col 0 row 0 fails");
  plonkish_build(&c);
  p_advice[0][0] = bn(8u);
  expect_unsat("rotation wrap", &c, "gate wrap poly 0 fails on row 15");
  plonkish_build(&c);
  p_advice[0][5] = BN254_R;
  expect_unsat("bn254 canonical", &c, "non-canonical advice value at col 0 row 5");
  air_build(&c);
  a_advice[0][2].w[0] = FG_MODULUS;
  expect_unsat("goldilocks canonical", &c, "non-canonical advice value at col 0 row 2");
  plonkish_build(&c);
  c.used_rows = P_ROWS - CIR_PLONKISH_BLINDING + 1u;
  expect_unsat("blinding", &c, "leaves no room for blinding");

  {
    char meta[64];
    plonkish_build(&c);
    snprintf(meta, sizeof meta, "\"k\":4,\"rows\":%u", (unsigned)c.used_rows);
    expect_json(&c, 1, "{\"trustee-plonkish\":1,\"field\":\"bn254-fr\",\"circuits\":[", meta, "\"synth-plonkish\"");
    air_build(&c);
    expect_json(&c, 0, "{\"trustee-air\":1,\"field\":\"goldilocks\",\"circuits\":[", "\"k\":2,\"rows\":4", "\"pub\":0}");
  }

  lowered_rows();

  if (failures != 0u || synth_rows != 8u || unsat_rows != 8u || json_rows != 2u) {
    printf("cirtool: %u failures, %u synth rows, %u unsat rows, %u json rows\n", failures, synth_rows, unsat_rows, json_rows);
    return 1;
  }
  printf("cir synth rows: %u checked\n", synth_rows);
  printf("cir unsat rows: %u checked\n", unsat_rows);
  printf("cir json rows: %u checked\n", json_rows);
  return 0;
}
