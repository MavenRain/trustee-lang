/* AIR JSON printer (trustee-air v1, Goldilocks F_p), S6b U6.
 * Emits one JSON bundle holding every lowered zkProve circuit and witness:
 * trace columns, periodic fixed columns, boundary constraints, and transition
 * polynomials over rotations 0 and 1, with canonical 0x-prefixed lowercase
 * hex field elements.
 * C99 and TinyCC safe: no 128-bit integers, exhaustive enum switches. */
#include "air.h"

#include <string.h>

#include "base/field.h"

#define AIR_MAX_CIRCUITS 256u

static int air_io_fail(Diag *diag) {
  return diag_fail(diag, "IO", NULL, "failed to write air json");
}

static int air_put_raw(FILE *out, const char *s, Diag *diag) {
  if (fputs(s, out) == EOF)
    return air_io_fail(diag);
  return 1;
}

static int air_put_ch(FILE *out, int ch, Diag *diag) {
  if (fputc(ch, out) == EOF)
    return air_io_fail(diag);
  return 1;
}

static int air_put_u32(FILE *out, uint32_t v, Diag *diag) {
  if (fprintf(out, "%u", (unsigned)v) < 0)
    return air_io_fail(diag);
  return 1;
}

static int air_put_str(FILE *out, const char *s, const char *def, Diag *diag) {
  size_t i;
  if (s == NULL || s[0] == '\0')
    return diag_fail(diag, "CIRCUIT_LOWER", def, "empty json string in circuit");
  if (!air_put_ch(out, '"', diag))
    return 0;
  for (i = 0; s[i] != '\0'; i++) {
    unsigned char ch = (unsigned char)s[i];
    if (ch < 0x20u || ch == '\\' || ch == '"')
      return diag_fail(diag, "CIRCUIT_LOWER", def, "unsupported character in json string");
    if (fputc((int)ch, out) == EOF)
      return air_io_fail(diag);
  }
  return air_put_ch(out, '"', diag);
}

static int air_put_fe(FILE *out, const CirVal *val, const char *def, Diag *diag) {
  char buf[19];
  if (val->w[1] != 0u || val->w[2] != 0u || val->w[3] != 0u || val->w[0] >= FG_MODULUS)
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "non-canonical goldilocks field element");
  fg_to_hex(buf, val->w[0]);
  if (!air_put_ch(out, '"', diag) || !air_put_raw(out, buf, diag) || !air_put_ch(out, '"', diag))
    return 0;
  return 1;
}

static const char *air_col_short(CirColKind kind) {
  switch (kind) {
    case CIR_COL_ADVICE:
      return "a";
    case CIR_COL_FIXED:
      return "f";
    case CIR_COL_INSTANCE:
      return "i";
  }
  return NULL;
}

static int air_put_expr(FILE *out, const CirExpr *e, uint32_t depth, const char *def, Diag *diag) {
  if (e == NULL)
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "null constraint expression");
  if (depth >= CIR_MAX_EXPR_DEPTH)
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "constraint expression exceeds depth %u", CIR_MAX_EXPR_DEPTH);
  switch (e->kind) {
    case CIR_EXPR_CONST:
      if (!air_put_raw(out, "{\"c\":", diag) || !air_put_fe(out, &e->val, def, diag) || !air_put_ch(out, '}', diag))
        return 0;
      return 1;
    case CIR_EXPR_QUERY: {
      const char *tag = air_col_short(e->col_kind);
      if (tag == NULL)
        return diag_fail(diag, "CIRCUIT_UNSAT", def, "unknown column kind in expression");
      if (fprintf(out, "{\"%s\":[%u,%ld]}", tag, (unsigned)e->col, (long)e->rot) < 0)
        return air_io_fail(diag);
      return 1;
    }
    case CIR_EXPR_NEG:
      if (!air_put_raw(out, "{\"-\":", diag) ||
          !air_put_expr(out, e->a, depth + 1u, def, diag) ||
          !air_put_ch(out, '}', diag))
        return 0;
      return 1;
    case CIR_EXPR_ADD:
      if (!air_put_raw(out, "{\"+\":[", diag) ||
          !air_put_expr(out, e->a, depth + 1u, def, diag) ||
          !air_put_ch(out, ',', diag) ||
          !air_put_expr(out, e->b, depth + 1u, def, diag) ||
          !air_put_raw(out, "]}", diag))
        return 0;
      return 1;
    case CIR_EXPR_MUL:
      if (!air_put_raw(out, "{\"*\":[", diag) ||
          !air_put_expr(out, e->a, depth + 1u, def, diag) ||
          !air_put_ch(out, ',', diag) ||
          !air_put_expr(out, e->b, depth + 1u, def, diag) ||
          !air_put_raw(out, "]}", diag))
        return 0;
      return 1;
  }
  return diag_fail(diag, "CIRCUIT_UNSAT", def, "unknown expression kind");
}

static int air_put_col(FILE *out, const CirVal *col, uint32_t len, const char *def, Diag *diag) {
  uint32_t r;
  if (!air_put_ch(out, '[', diag))
    return 0;
  for (r = 0; r < len; r++) {
    if (r > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_fe(out, &col[r], def, diag))
      return 0;
  }
  return air_put_ch(out, ']', diag);
}

static int air_put_boundary(FILE *out, const CirCircuit *c, const CirBoundary *b, Diag *diag) {
  if (b->col >= c->advice_count || b->row >= c->rows)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "boundary cell is outside the trace");
  if (b->is_pub && b->pub_idx >= c->public_count)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "boundary public index is out of range");
  if (fprintf(out, "{\"col\":%u,\"row\":%u,", (unsigned)b->col, (unsigned)b->row) < 0)
    return air_io_fail(diag);
  if (b->is_pub) {
    if (fprintf(out, "\"pub\":%u}", (unsigned)b->pub_idx) < 0)
      return air_io_fail(diag);
    return 1;
  }
  if (!air_put_raw(out, "\"val\":", diag) || !air_put_fe(out, &b->val, c->name, diag) || !air_put_ch(out, '}', diag))
    return 0;
  return 1;
}

static int air_check_shape(const CirCircuit *c, Diag *diag) {
  if (c->field != CIR_FIELD_GOLDILOCKS || c->mode != CIR_MODE_AIR)
    return diag_fail(diag, "CIRCUIT_FIELD", c->name, "air printer requires goldilocks air circuit");
  if (c->k < 1u || c->k > CIR_MAX_K || c->rows != (1u << c->k) || c->used_rows != c->rows)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "invalid air domain size");
  if (c->advice_count == 0u || c->advice_count > CIR_MAX_COLS ||
      c->fixed_count > CIR_MAX_COLS || c->instance_count > CIR_MAX_COLS)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "column count exceeds limit");
  if (c->public_count > c->rows)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "public inputs exceed the trace rows");
  if (c->instance_count == 0u && c->public_count > 0u)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "public inputs require an instance column");
  if (c->copy_count != 0u || c->lookup_count != 0u)
    return diag_fail(diag, "CIRCUIT_LOWER", c->name, "air circuit has copies or lookups");
  return 1;
}

static int air_put_circuit(FILE *out, const CirCircuit *c, Diag *diag) {
  uint32_t i;
  uint32_t j;
  if (!air_check_shape(c, diag))
    return 0;

  /* Entry object: {"circuit":{...},"witness":{...}} */
  if (!air_put_raw(out, "{\"circuit\":{\"name\":", diag) ||
      !air_put_str(out, c->name, c->name, diag) ||
      !air_put_raw(out, ",\"field\":\"goldilocks\",\"k\":", diag) ||
      !air_put_u32(out, c->k, diag) ||
      !air_put_raw(out, ",\"rows\":", diag) ||
      !air_put_u32(out, c->rows, diag) ||
      !air_put_raw(out, ",\"trace_width\":", diag) ||
      !air_put_u32(out, c->advice_count, diag) ||
      !air_put_raw(out, ",\"fixed\":", diag) ||
      !air_put_u32(out, c->fixed_count, diag) ||
      !air_put_raw(out, ",\"instance\":", diag) ||
      !air_put_u32(out, c->instance_count, diag) ||
      !air_put_raw(out, ",\"public\":", diag) ||
      !air_put_u32(out, c->public_count, diag) ||
      !air_put_raw(out, ",\"boundaries\":[", diag))
    return 0;

  for (i = 0; i < c->boundary_count; i++) {
    if (i > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_boundary(out, c, &c->boundaries[i], diag))
      return 0;
  }

  if (!air_put_raw(out, "],\"transitions\":[", diag))
    return 0;
  for (i = 0; i < c->gate_count; i++) {
    const CirGate *g = &c->gates[i];
    if (i > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_raw(out, "{\"name\":", diag) ||
        !air_put_str(out, g->name, c->name, diag) ||
        !air_put_raw(out, ",\"polys\":[", diag))
      return 0;
    for (j = 0; j < g->poly_count; j++) {
      if (j > 0u && !air_put_ch(out, ',', diag))
        return 0;
      if (!air_put_expr(out, g->polys[j], 0u, c->name, diag))
        return 0;
    }
    if (!air_put_raw(out, "]}", diag))
      return 0;
  }

  if (!air_put_raw(out, "],\"fixed_values\":[", diag))
    return 0;
  for (i = 0; i < c->fixed_count; i++) {
    if (i > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_col(out, c->fixed[i], c->rows, c->name, diag))
      return 0;
  }

  if (!air_put_raw(out, "]},\"witness\":{\"name\":", diag) ||
      !air_put_str(out, c->name, c->name, diag) ||
      !air_put_raw(out, ",\"trace\":[", diag))
    return 0;
  for (i = 0; i < c->advice_count; i++) {
    if (i > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_col(out, c->advice[i], c->rows, c->name, diag))
      return 0;
  }

  if (!air_put_raw(out, "],\"instance\":[", diag))
    return 0;
  for (i = 0; i < c->instance_count; i++) {
    uint32_t ilen = i == 0u ? c->public_count : 0u;
    if (i > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_col(out, c->instance[i], ilen, c->name, diag))
      return 0;
  }

  return air_put_raw(out, "]}}", diag);
}

int air_write(const CirProgram *prog, FILE *out, Diag *diag) {
  size_t i;
  if (prog == NULL || out == NULL)
    return diag_fail(diag, "IO", NULL, "invalid air writer argument");
  if (prog->field != CIR_FIELD_GOLDILOCKS || prog->mode != CIR_MODE_AIR)
    return diag_fail(diag, "CIRCUIT_FIELD", NULL, "air printer requires goldilocks air circuits");
  if (prog->circuit_count == 0u)
    return diag_fail(diag, "CIRCUIT_ENTRY", NULL, "program has no circuits to print");
  if (prog->circuit_count > AIR_MAX_CIRCUITS)
    return diag_fail(diag, "CIRCUIT_LOWER", NULL, "circuit count exceeds %u", AIR_MAX_CIRCUITS);

  if (!air_put_raw(out, "{\"trustee-air\":1,\"field\":\"goldilocks\",\"circuits\":[", diag))
    return 0;
  for (i = 0; i < prog->circuit_count; i++) {
    if (i > 0u && !air_put_ch(out, ',', diag))
      return 0;
    if (!air_put_circuit(out, &prog->circuits[i], diag))
      return 0;
  }
  if (!air_put_raw(out, "]}\n", diag))
    return 0;
  if (ferror(out))
    return air_io_fail(diag);
  return 1;
}
