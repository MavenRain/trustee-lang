/* Shared field-parametric Constraint IR (CIR) for PLONKish (BN254) and AIR
 * (Goldilocks) targets (S6b U5). C99 and TinyCC safe: no 128-bit
 * integers. */
#ifndef LANG_CIR_H
#define LANG_CIR_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "front/base.h"
#include "front/core.h"

/* Limits aligned with the E-4 checker and TinyCC memory safety. */
#define CIR_MAX_K 16u
#define CIR_MAX_ROWS (1u << CIR_MAX_K)
#define CIR_MAX_COLS 64u
#define CIR_MAX_EXPR_DEPTH 200u
#define CIR_MAX_WIRES 4096u
#define CIR_PLONKISH_BLINDING 6u

typedef enum {
  CIR_FIELD_BN254,
  CIR_FIELD_GOLDILOCKS
} CirField;

typedef enum {
  CIR_MODE_PLONKISH, /* BN254: 3 advice cols, selectors, gates, copies, lookups */
  CIR_MODE_AIR       /* Goldilocks: trace cols, periodic fixed cols, boundaries, transitions */
} CirMode;

/* Canonical field element:
 * BN254: 4 u64 words low-first, value < r.
 * Goldilocks: w[0] < FG_MODULUS, w[1..3] == 0. */
typedef struct {
  uint64_t w[4];
} CirVal;

typedef enum {
  CIR_COL_ADVICE,
  CIR_COL_FIXED,
  CIR_COL_INSTANCE
} CirColKind;

typedef struct {
  CirColKind kind;
  uint32_t col;
  uint32_t row;
} CirCell;

typedef enum {
  CIR_EXPR_CONST,
  CIR_EXPR_QUERY,
  CIR_EXPR_NEG,
  CIR_EXPR_ADD,
  CIR_EXPR_MUL
} CirExprKind;

typedef struct CirExpr CirExpr;
struct CirExpr {
  CirExprKind kind;
  CirVal val;          /* CIR_EXPR_CONST */
  CirColKind col_kind; /* CIR_EXPR_QUERY */
  uint32_t col;        /* CIR_EXPR_QUERY */
  int32_t rot;         /* CIR_EXPR_QUERY: row rotation (0 or 1 in S6) */
  const CirExpr *a;    /* CIR_EXPR_NEG, CIR_EXPR_ADD, CIR_EXPR_MUL */
  const CirExpr *b;    /* CIR_EXPR_ADD, CIR_EXPR_MUL */
};

typedef struct {
  const char *name;
  const CirExpr *const *polys;
  uint32_t poly_count;
} CirGate;

typedef struct {
  CirCell a;
  CirCell b;
} CirCopy;

typedef struct {
  const char *name;
  const CirExpr *const *inputs;
  const CirExpr *const *tables;
  uint32_t width;
} CirLookup;

/* AIR boundary constraint: advice[col][row] == (is_pub ? instance[0][pub_idx] : val). */
typedef struct {
  uint32_t col;
  uint32_t row;
  int is_pub;
  uint32_t pub_idx;
  CirVal val;
} CirBoundary;

typedef struct {
  const char *name;
  CirField field;
  CirMode mode;
  uint32_t k;         /* rows == (1u << k) */
  uint32_t rows;      /* full domain size 2^k */
  uint32_t used_rows; /* active rows before padding / blinding */
  uint32_t advice_count;
  uint32_t fixed_count;
  uint32_t instance_count;
  uint32_t public_count;
  CirVal **advice;
  CirVal **fixed;
  CirVal **instance;
  const char *const *advice_names;
  const char *const *fixed_names;
  const CirGate *gates;
  uint32_t gate_count;
  const CirCopy *copies;
  uint32_t copy_count;
  const CirLookup *lookups;
  uint32_t lookup_count;
  const CirBoundary *boundaries;
  uint32_t boundary_count;
} CirCircuit;

typedef struct {
  CirField field;
  CirMode mode;
  CirCircuit *circuits;
  size_t circuit_count;
} CirProgram;

/* Field element helpers (BN254 Fr and Goldilocks F_p, no 128-bit ints). */
CirVal cir_val_zero(void);
CirVal cir_val_one(void);
CirVal cir_val_u64(CirField field, uint64_t x);
int cir_val_is_zero(const CirVal *a);
int cir_val_eq(const CirVal *a, const CirVal *b);
int cir_val_canonical(CirField field, const CirVal *a);
void cir_val_add(CirField field, CirVal *out, const CirVal *a, const CirVal *b);
void cir_val_sub(CirField field, CirVal *out, const CirVal *a, const CirVal *b);
void cir_val_mul(CirField field, CirVal *out, const CirVal *a, const CirVal *b);
void cir_val_neg(CirField field, CirVal *out, const CirVal *a);
/* Returns 1 and writes a^-1 on nonzero input; returns 0 when a == 0. */
int cir_val_inv(CirField field, CirVal *out, const CirVal *a);

/* In-process E-4 check: evaluates every gate, copy, lookup, and boundary of C
 * on its witness. Returns 1 on satisfaction, else 0 with CIRCUIT_UNSAT. */
int cir_check(const CirCircuit *c, Diag *diag);

/* Lowers every top-level zkProve definition of M for MODE (BN254 for PLONKish,
 * Goldilocks for AIR), checks unconstrained wires and E-4 satisfaction.
 * Returns 1, or 0 after a diagnostic. */
int circuit_lower_program(Machine *m, CirMode mode, CirProgram *prog);

/* U2 summary output (one line per checked circuit). Returns 1 on write ok. */
int circuit_write_summary(const CirProgram *prog, FILE *out);

#endif
