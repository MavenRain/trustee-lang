/* PLONKish JSON printer (trustee-plonkish v1, BN254 Fr), S6b U6.
 * Emits one JSON bundle holding every lowered zkProve circuit and witness
 * with canonical 0x-prefixed lowercase hex field elements.
 * C99 and TinyCC safe: no 128-bit integers, exhaustive enum switches. */
#include "plonkish.h"

#include <string.h>

#include "base/field.h"

#define PK_MAX_CIRCUITS 256u

static int pk_io_fail(Diag *diag) {
  return diag_fail(diag, "IO", NULL, "failed to write plonkish json");
}

static int pk_put_raw(FILE *out, const char *s, Diag *diag) {
  if (fputs(s, out) == EOF)
    return pk_io_fail(diag);
  return 1;
}

static int pk_put_ch(FILE *out, int ch, Diag *diag) {
  if (fputc(ch, out) == EOF)
    return pk_io_fail(diag);
  return 1;
}

static int pk_put_u32(FILE *out, uint32_t v, Diag *diag) {
  if (fprintf(out, "%u", (unsigned)v) < 0)
    return pk_io_fail(diag);
  return 1;
}

static int pk_put_str(FILE *out, const char *s, const char *def, Diag *diag) {
  size_t i;
  if (s == NULL || s[0] == '\0')
    return diag_fail(diag, "CIRCUIT_LOWER", def, "empty json string in circuit");
  if (!pk_put_ch(out, '"', diag))
    return 0;
  for (i = 0; s[i] != '\0'; i++) {
    unsigned char ch = (unsigned char)s[i];
    if (ch < 0x20u || ch == '\\' || ch == '"')
      return diag_fail(diag, "CIRCUIT_LOWER", def, "unsupported character in json string");
    if (fputc((int)ch, out) == EOF)
      return pk_io_fail(diag);
  }
  return pk_put_ch(out, '"', diag);
}

static int pk_put_fe(FILE *out, const CirVal *val, const char *def, Diag *diag) {
  Fe fe;
  char buf[67];
  if (!fr_from_u64x4(&fe, val->w))
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "non-canonical bn254 field element");
  fr_to_hex(buf, &fe);
  if (!pk_put_ch(out, '"', diag) || !pk_put_raw(out, buf, diag) || !pk_put_ch(out, '"', diag))
    return 0;
  return 1;
}

static const char *pk_col_short(CirColKind kind) {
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

static const char *pk_col_name(CirColKind kind) {
  switch (kind) {
    case CIR_COL_ADVICE:
      return "advice";
    case CIR_COL_FIXED:
      return "fixed";
    case CIR_COL_INSTANCE:
      return "instance";
  }
  return NULL;
}

static int pk_put_expr(FILE *out, const CirExpr *e, uint32_t depth, const char *def, Diag *diag) {
  if (e == NULL)
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "null constraint expression");
  if (depth >= CIR_MAX_EXPR_DEPTH)
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "constraint expression exceeds depth %u", CIR_MAX_EXPR_DEPTH);
  switch (e->kind) {
    case CIR_EXPR_CONST:
      if (!pk_put_raw(out, "{\"c\":", diag) || !pk_put_fe(out, &e->val, def, diag) || !pk_put_ch(out, '}', diag))
        return 0;
      return 1;
    case CIR_EXPR_QUERY: {
      const char *tag = pk_col_short(e->col_kind);
      if (tag == NULL)
        return diag_fail(diag, "CIRCUIT_UNSAT", def, "unknown column kind in expression");
      if (fprintf(out, "{\"%s\":[%u,%ld]}", tag, (unsigned)e->col, (long)e->rot) < 0)
        return pk_io_fail(diag);
      return 1;
    }
    case CIR_EXPR_NEG:
      if (!pk_put_raw(out, "{\"-\":", diag) ||
          !pk_put_expr(out, e->a, depth + 1u, def, diag) ||
          !pk_put_ch(out, '}', diag))
        return 0;
      return 1;
    case CIR_EXPR_ADD:
      if (!pk_put_raw(out, "{\"+\":[", diag) ||
          !pk_put_expr(out, e->a, depth + 1u, def, diag) ||
          !pk_put_ch(out, ',', diag) ||
          !pk_put_expr(out, e->b, depth + 1u, def, diag) ||
          !pk_put_raw(out, "]}", diag))
        return 0;
      return 1;
    case CIR_EXPR_MUL:
      if (!pk_put_raw(out, "{\"*\":[", diag) ||
          !pk_put_expr(out, e->a, depth + 1u, def, diag) ||
          !pk_put_ch(out, ',', diag) ||
          !pk_put_expr(out, e->b, depth + 1u, def, diag) ||
          !pk_put_raw(out, "]}", diag))
        return 0;
      return 1;
  }
  return diag_fail(diag, "CIRCUIT_UNSAT", def, "unknown expression kind");
}

static int pk_put_cell(FILE *out, const CirCell *cell, const char *def, Diag *diag) {
  const char *cname = pk_col_name(cell->kind);
  if (cname == NULL)
    return diag_fail(diag, "CIRCUIT_UNSAT", def, "unknown column kind in copy");
  if (fprintf(out, "{\"col\":\"%s\",\"index\":%u,\"row\":%u}", cname, (unsigned)cell->col, (unsigned)cell->row) < 0)
    return pk_io_fail(diag);
  return 1;
}

static int pk_put_col(FILE *out, const CirVal *col, uint32_t len, const char *def, Diag *diag) {
  uint32_t r;
  if (!pk_put_ch(out, '[', diag))
    return 0;
  for (r = 0; r < len; r++) {
    if (r > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_fe(out, &col[r], def, diag))
      return 0;
  }
  return pk_put_ch(out, ']', diag);
}

static int pk_put_circuit(FILE *out, const CirCircuit *c, Diag *diag) {
  uint32_t i;
  uint32_t j;
  if (c->field != CIR_FIELD_BN254 || c->mode != CIR_MODE_PLONKISH)
    return diag_fail(diag, "CIRCUIT_FIELD", c->name, "plonkish printer requires bn254 plonkish circuit");
  if (c->k < 1u || c->k > CIR_MAX_K || c->rows != (1u << c->k))
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "invalid plonkish domain size");
  if (c->used_rows + CIR_PLONKISH_BLINDING > c->rows ||
      c->public_count + CIR_PLONKISH_BLINDING > c->rows)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "plonkish rows exceed blinding headroom");
  if (c->advice_count > CIR_MAX_COLS || c->fixed_count > CIR_MAX_COLS || c->instance_count > CIR_MAX_COLS)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "column count exceeds limit");
  if (c->instance_count == 0u && c->public_count > 0u)
    return diag_fail(diag, "CIRCUIT_UNSAT", c->name, "public inputs require an instance column");

  /* Entry object: {"circuit":{...},"witness":{...}} */
  if (!pk_put_raw(out, "{\"circuit\":{\"name\":", diag) ||
      !pk_put_str(out, c->name, c->name, diag) ||
      !pk_put_raw(out, ",\"field\":\"bn254-fr\",\"k\":", diag) ||
      !pk_put_u32(out, c->k, diag) ||
      !pk_put_raw(out, ",\"rows\":", diag) ||
      !pk_put_u32(out, c->used_rows, diag) ||
      !pk_put_raw(out, ",\"advice\":", diag) ||
      !pk_put_u32(out, c->advice_count, diag) ||
      !pk_put_raw(out, ",\"fixed\":", diag) ||
      !pk_put_u32(out, c->fixed_count, diag) ||
      !pk_put_raw(out, ",\"instance\":", diag) ||
      !pk_put_u32(out, c->instance_count, diag) ||
      !pk_put_raw(out, ",\"gates\":[", diag))
    return 0;

  for (i = 0; i < c->gate_count; i++) {
    const CirGate *g = &c->gates[i];
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_raw(out, "{\"name\":", diag) ||
        !pk_put_str(out, g->name, c->name, diag) ||
        !pk_put_raw(out, ",\"polys\":[", diag))
      return 0;
    for (j = 0; j < g->poly_count; j++) {
      if (j > 0u && !pk_put_ch(out, ',', diag))
        return 0;
      if (!pk_put_expr(out, g->polys[j], 0u, c->name, diag))
        return 0;
    }
    if (!pk_put_raw(out, "]}", diag))
      return 0;
  }

  if (!pk_put_raw(out, "],\"lookups\":[", diag))
    return 0;
  for (i = 0; i < c->lookup_count; i++) {
    const CirLookup *lk = &c->lookups[i];
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_raw(out, "{\"name\":", diag) ||
        !pk_put_str(out, lk->name, c->name, diag) ||
        !pk_put_raw(out, ",\"inputs\":[", diag))
      return 0;
    for (j = 0; j < lk->width; j++) {
      if (j > 0u && !pk_put_ch(out, ',', diag))
        return 0;
      if (!pk_put_expr(out, lk->inputs[j], 0u, c->name, diag))
        return 0;
    }
    if (!pk_put_raw(out, "],\"tables\":[", diag))
      return 0;
    for (j = 0; j < lk->width; j++) {
      if (j > 0u && !pk_put_ch(out, ',', diag))
        return 0;
      if (!pk_put_expr(out, lk->tables[j], 0u, c->name, diag))
        return 0;
    }
    if (!pk_put_raw(out, "]}", diag))
      return 0;
  }

  if (!pk_put_raw(out, "],\"copies\":[", diag))
    return 0;
  for (i = 0; i < c->copy_count; i++) {
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_ch(out, '[', diag) ||
        !pk_put_cell(out, &c->copies[i].a, c->name, diag) ||
        !pk_put_ch(out, ',', diag) ||
        !pk_put_cell(out, &c->copies[i].b, c->name, diag) ||
        !pk_put_ch(out, ']', diag))
      return 0;
  }

  if (!pk_put_raw(out, "],\"fixed_values\":[", diag))
    return 0;
  for (i = 0; i < c->fixed_count; i++) {
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_col(out, c->fixed[i], c->used_rows, c->name, diag))
      return 0;
  }

  if (!pk_put_raw(out, "],\"public\":", diag) ||
      !pk_put_u32(out, c->public_count, diag) ||
      !pk_put_raw(out, "},\"witness\":{\"name\":", diag) ||
      !pk_put_str(out, c->name, c->name, diag) ||
      !pk_put_raw(out, ",\"advice\":[", diag))
    return 0;

  for (i = 0; i < c->advice_count; i++) {
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_col(out, c->advice[i], c->used_rows, c->name, diag))
      return 0;
  }

  if (!pk_put_raw(out, "],\"instance\":[", diag))
    return 0;
  for (i = 0; i < c->instance_count; i++) {
    uint32_t ilen = i == 0u ? c->public_count : 0u;
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_col(out, c->instance[i], ilen, c->name, diag))
      return 0;
  }

  return pk_put_raw(out, "]}}", diag);
}

int plonkish_write(const CirProgram *prog, FILE *out, Diag *diag) {
  size_t i;
  if (prog == NULL || out == NULL)
    return diag_fail(diag, "IO", NULL, "invalid plonkish writer argument");
  if (prog->field != CIR_FIELD_BN254 || prog->mode != CIR_MODE_PLONKISH)
    return diag_fail(diag, "CIRCUIT_FIELD", NULL, "plonkish printer requires bn254 plonkish circuits");
  if (prog->circuit_count == 0u)
    return diag_fail(diag, "CIRCUIT_ENTRY", NULL, "program has no circuits to print");
  if (prog->circuit_count > PK_MAX_CIRCUITS)
    return diag_fail(diag, "CIRCUIT_LOWER", NULL, "circuit count exceeds %u", PK_MAX_CIRCUITS);

  if (!pk_put_raw(out, "{\"trustee-plonkish\":1,\"field\":\"bn254-fr\",\"circuits\":[", diag))
    return 0;
  for (i = 0; i < prog->circuit_count; i++) {
    if (i > 0u && !pk_put_ch(out, ',', diag))
      return 0;
    if (!pk_put_circuit(out, &prog->circuits[i], diag))
      return 0;
  }
  if (!pk_put_raw(out, "]}\n", diag))
    return 0;
  if (ferror(out))
    return pk_io_fail(diag);
  return 1;
}
