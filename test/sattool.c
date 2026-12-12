/* Constraint satisfaction checker for trustee-lang PLONKish and Goldilocks AIR
 * JSON bundles (S6b U7 and U8). Usage: sattool FILE.
 *
 * Exit 0 and print `ok: N circuits, N witnesses` on stdout when every circuit
 * and witness is well-formed and satisfies every constraint (PLONKish: gates,
 * lookups, copies; AIR: boundaries, transitions).
 * Exit 1 and print `sattool: CODE: MSG` on stderr at the first failure
 * (codes: SAT_JSON, SAT_IR, SAT_GATE, SAT_LOOKUP, SAT_COPY, SAT_BOUNDARY,
 * SAT_TRANSITION).
 * Exit 2 and print `sattool: USAGE: sattool FILE (trustee-plonkish or trustee-air JSON)`
 * on stderr on bad arguments.
 *
 * C99 and TinyCC safe: no 128-bit integers, exhaustive enum switches. */
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/field.h"
#include "front/base.h"

#define SAT_FILE_MAX ((size_t)64u << 20)
#define SAT_ARENA_LIMIT ((size_t)256u << 20)
#define SAT_DEPTH_LIMIT 200u
#define SAT_OBJECT_KEYS_MAX 64u
#define SAT_K_MAX 16u
#define SAT_COLUMNS_MAX 64u
#define SAT_CIRCUITS_MAX 256u
#define SAT_PLONKISH_BLINDING 6u
#define SAT_FE_TEXT_MAX 67u
#define SAT_LOOKUP_MEM_MAX ((size_t)256u << 20)

/* ---- Error sink (first failure wins) ---- */

typedef struct {
  int set;
  const char *code;
  char msg[512];
} SatErr;

static int sat_fail(SatErr *err, const char *code, const char *fmt, ...) {
  va_list ap;
  if (err->set)
    return 0;
  err->set = 1;
  err->code = code;
  va_start(ap, fmt);
  vsnprintf(err->msg, sizeof err->msg, fmt, ap);
  va_end(ap);
  return 0;
}

static int sat_cir_fail(SatErr *err, const char *cname, const char *code, const char *fmt, ...) {
  va_list ap;
  char body[400];
  if (err->set)
    return 0;
  err->set = 1;
  err->code = code;
  va_start(ap, fmt);
  vsnprintf(body, sizeof body, fmt, ap);
  va_end(ap);
  if (cname != NULL && cname[0] != '\0')
    snprintf(err->msg, sizeof err->msg, "circuit %s: %s", cname, body);
  else
    snprintf(err->msg, sizeof err->msg, "%s", body);
  return 0;
}

/* ---- Field dispatch (BN254 Fr and Goldilocks F_p) ---- */

typedef enum {
  SAT_F_BN254,
  SAT_F_GOLDILOCKS
} SatField;

typedef struct {
  uint64_t w[4];
} SatVal;

static SatVal sat_val_zero(void) {
  SatVal z;
  z.w[0] = 0u;
  z.w[1] = 0u;
  z.w[2] = 0u;
  z.w[3] = 0u;
  return z;
}

static int sat_val_is_zero(const SatVal *a) {
  return (a->w[0] | a->w[1] | a->w[2] | a->w[3]) == 0u ? 1 : 0;
}

static int sat_val_eq(const SatVal *a, const SatVal *b) {
  return a->w[0] == b->w[0] && a->w[1] == b->w[1] &&
         a->w[2] == b->w[2] && a->w[3] == b->w[3];
}

static int sat_val_cmp(const SatVal *a, const SatVal *b) {
  unsigned i;
  for (i = 0; i < 4u; i++) {
    if (a->w[i] < b->w[i])
      return -1;
    if (a->w[i] > b->w[i])
      return 1;
  }
  return 0;
}

static void sat_val_add(SatField f, SatVal *out, const SatVal *a, const SatVal *b) {
  switch (f) {
    case SAT_F_BN254: {
      Fe fa;
      Fe fb;
      Fe fc;
      (void)fr_from_u64x4(&fa, a->w);
      (void)fr_from_u64x4(&fb, b->w);
      fr_add(&fc, &fa, &fb);
      fr_to_u64x4(out->w, &fc);
      return;
    }
    case SAT_F_GOLDILOCKS:
      out->w[0] = fg_add(a->w[0], b->w[0]);
      out->w[1] = 0u;
      out->w[2] = 0u;
      out->w[3] = 0u;
      return;
  }
}

static void sat_val_mul(SatField f, SatVal *out, const SatVal *a, const SatVal *b) {
  switch (f) {
    case SAT_F_BN254: {
      Fe fa;
      Fe fb;
      Fe fc;
      (void)fr_from_u64x4(&fa, a->w);
      (void)fr_from_u64x4(&fb, b->w);
      fr_mul(&fc, &fa, &fb);
      fr_to_u64x4(out->w, &fc);
      return;
    }
    case SAT_F_GOLDILOCKS:
      out->w[0] = fg_mul(a->w[0], b->w[0]);
      out->w[1] = 0u;
      out->w[2] = 0u;
      out->w[3] = 0u;
      return;
  }
}

static void sat_val_neg(SatField f, SatVal *out, const SatVal *a) {
  switch (f) {
    case SAT_F_BN254: {
      Fe fa;
      Fe fc;
      (void)fr_from_u64x4(&fa, a->w);
      fr_neg(&fc, &fa);
      fr_to_u64x4(out->w, &fc);
      return;
    }
    case SAT_F_GOLDILOCKS:
      out->w[0] = fg_neg(a->w[0]);
      out->w[1] = 0u;
      out->w[2] = 0u;
      out->w[3] = 0u;
      return;
  }
}

static void sat_val_to_hex(SatField f, char out[SAT_FE_TEXT_MAX], const SatVal *a) {
  switch (f) {
    case SAT_F_BN254: {
      Fe fa;
      (void)fr_from_u64x4(&fa, a->w);
      fr_to_hex(out, &fa);
      return;
    }
    case SAT_F_GOLDILOCKS:
      fg_to_hex(out, a->w[0]);
      return;
  }
}

/* Parses canonical 0x-prefixed lowercase hex field element via round trip. */
static int sat_val_parse(SatField f, SatVal *out, const char *s, size_t len) {
  if (len < 3u || len > 66u || s[0] != '0' || s[1] != 'x')
    return 0;
  switch (f) {
    case SAT_F_BN254: {
      Fe fe;
      char canon[67];
      if (!fr_from_hex(&fe, s + 2, len - 2u))
        return 0;
      fr_to_hex(canon, &fe);
      if (strlen(canon) != len || memcmp(canon, s, len) != 0)
        return 0;
      fr_to_u64x4(out->w, &fe);
      return 1;
    }
    case SAT_F_GOLDILOCKS: {
      uint64_t v;
      char canon[19];
      if (len > 18u || !fg_from_hex(&v, s + 2, len - 2u))
        return 0;
      fg_to_hex(canon, v);
      if (strlen(canon) != len || memcmp(canon, s, len) != 0)
        return 0;
      out->w[0] = v;
      out->w[1] = 0u;
      out->w[2] = 0u;
      out->w[3] = 0u;
      return 1;
    }
  }
  return 0;
}

/* ---- Strict JSON parser ---- */

typedef enum {
  J_OBJ,
  J_ARR,
  J_STR,
  J_INT
} JKind;

typedef struct JNode JNode;
struct JNode {
  JKind kind;
  const char *str;
  size_t str_len;
  int64_t num;
  const char **keys;
  JNode **items;
  size_t count;
};

typedef struct {
  const char *src;
  size_t len;
  size_t pos;
  uint32_t depth;
  Arena *arena;
  SatErr *err;
} JReader;

static void *jfail(JReader *r, const char *msg) {
  sat_fail(r->err, "SAT_JSON", "byte %lu: %s", (unsigned long)r->pos, msg);
  return NULL;
}

static void jspace(JReader *r) {
  while (r->pos < r->len) {
    char c = r->src[r->pos];
    if (c == ' ' || c == '\n' || c == '\r' || c == '\t')
      r->pos++;
    else
      break;
  }
}

static int jread_string(JReader *r, const char **out_str, size_t *out_len) {
  size_t start;
  size_t slen;
  char *copy;
  if (r->pos >= r->len || r->src[r->pos] != '"') {
    jfail(r, "expected a string");
    return 0;
  }
  r->pos++;
  start = r->pos;
  while (r->pos < r->len && r->src[r->pos] != '"') {
    unsigned char ch = (unsigned char)r->src[r->pos];
    if (ch == '\\' || ch < 0x20u) {
      jfail(r, "a string holds an escape or a control byte");
      return 0;
    }
    r->pos++;
  }
  if (r->pos >= r->len) {
    jfail(r, "a string has no end");
    return 0;
  }
  slen = r->pos - start;
  r->pos++;
  copy = arena_strndup(r->arena, r->src + start, slen);
  if (copy == NULL) {
    jfail(r, "arena limit reached");
    return 0;
  }
  *out_str = copy;
  if (out_len != NULL)
    *out_len = slen;
  return 1;
}

static JNode *jvalue(JReader *r);

static JNode *jobj(JReader *r) {
  const char **tkeys = NULL;
  JNode **tvals = NULL;
  size_t count = 0u;
  size_t cap = 0u;
  JNode *node;

  r->pos++; /* skip '{' */
  jspace(r);
  if (r->pos < r->len && r->src[r->pos] == '}') {
    r->pos++;
    node = arena_alloc(r->arena, sizeof *node);
    if (node == NULL)
      return jfail(r, "arena limit reached");
    node->kind = J_OBJ;
    return node;
  }

  r->depth++;
  for (;;) {
    const char *key = NULL;
    JNode *val;
    size_t i;

    jspace(r);
    if (r->pos >= r->len || r->src[r->pos] != '"') {
      jfail(r, "expected a key");
      goto fail;
    }
    if (!jread_string(r, &key, NULL))
      goto fail;
    /* The largest valid object has 12 keys. The cap bounds the duplicate-key scan below. */
    if (count >= SAT_OBJECT_KEYS_MAX) {
      jfail(r, "an object has too many keys");
      goto fail;
    }
    for (i = 0; i < count; i++) {
      if (strcmp(tkeys[i], key) == 0) {
        jfail(r, "a key occurs twice");
        goto fail;
      }
    }
    jspace(r);
    if (r->pos >= r->len || r->src[r->pos] != ':') {
      jfail(r, "expected ':'");
      goto fail;
    }
    r->pos++;
    val = jvalue(r);
    if (val == NULL)
      goto fail;

    if (count == cap) {
      size_t ncap = cap == 0u ? 8u : cap * 2u;
      const char **nk;
      JNode **nv;
      if (ncap < cap || ncap > SIZE_MAX / sizeof(JNode *)) {
        jfail(r, "arena limit reached");
        goto fail;
      }
      nk = realloc(tkeys, ncap * sizeof *nk);
      if (nk == NULL) {
        jfail(r, "arena limit reached");
        goto fail;
      }
      tkeys = nk;
      nv = realloc(tvals, ncap * sizeof *nv);
      if (nv == NULL) {
        jfail(r, "arena limit reached");
        goto fail;
      }
      tvals = nv;
      cap = ncap;
    }
    tkeys[count] = key;
    tvals[count] = val;
    count++;

    jspace(r);
    if (r->pos < r->len && r->src[r->pos] == ',') {
      r->pos++;
      continue;
    }
    if (r->pos < r->len && r->src[r->pos] == '}') {
      r->pos++;
      break;
    }
    jfail(r, "expected ',' or '}'");
    goto fail;
  }
  r->depth--;

  node = arena_alloc(r->arena, sizeof *node);
  if (node == NULL) {
    jfail(r, "arena limit reached");
    goto fail_nodepth;
  }
  node->kind = J_OBJ;
  node->count = count;
  node->keys = arena_alloc(r->arena, count * sizeof *node->keys);
  node->items = arena_alloc(r->arena, count * sizeof *node->items);
  if (node->keys == NULL || node->items == NULL) {
    jfail(r, "arena limit reached");
    goto fail_nodepth;
  }
  memcpy(node->keys, tkeys, count * sizeof *node->keys);
  memcpy(node->items, tvals, count * sizeof *node->items);
  free(tkeys);
  free(tvals);
  return node;

fail:
  r->depth--;
fail_nodepth:
  free(tkeys);
  free(tvals);
  return NULL;
}

static JNode *jarr(JReader *r) {
  JNode **tvals = NULL;
  size_t count = 0u;
  size_t cap = 0u;
  JNode *node;

  r->pos++; /* skip '[' */
  jspace(r);
  if (r->pos < r->len && r->src[r->pos] == ']') {
    r->pos++;
    node = arena_alloc(r->arena, sizeof *node);
    if (node == NULL)
      return jfail(r, "arena limit reached");
    node->kind = J_ARR;
    return node;
  }

  r->depth++;
  for (;;) {
    JNode *val = jvalue(r);
    if (val == NULL)
      goto fail;
    if (count == cap) {
      size_t ncap = cap == 0u ? 8u : cap * 2u;
      JNode **nv;
      if (ncap < cap || ncap > SIZE_MAX / sizeof(JNode *)) {
        jfail(r, "arena limit reached");
        goto fail;
      }
      nv = realloc(tvals, ncap * sizeof *nv);
      if (nv == NULL) {
        jfail(r, "arena limit reached");
        goto fail;
      }
      tvals = nv;
      cap = ncap;
    }
    tvals[count++] = val;

    jspace(r);
    if (r->pos < r->len && r->src[r->pos] == ',') {
      r->pos++;
      continue;
    }
    if (r->pos < r->len && r->src[r->pos] == ']') {
      r->pos++;
      break;
    }
    jfail(r, "expected ',' or the end of a list");
    goto fail;
  }
  r->depth--;

  node = arena_alloc(r->arena, sizeof *node);
  if (node == NULL) {
    jfail(r, "arena limit reached");
    goto fail_nodepth;
  }
  node->kind = J_ARR;
  node->count = count;
  node->items = arena_alloc(r->arena, count * sizeof *node->items);
  if (node->items == NULL) {
    jfail(r, "arena limit reached");
    goto fail_nodepth;
  }
  memcpy(node->items, tvals, count * sizeof *node->items);
  free(tvals);
  return node;

fail:
  r->depth--;
fail_nodepth:
  free(tvals);
  return NULL;
}

static JNode *jint(JReader *r) {
  int neg = 0;
  size_t start;
  unsigned digits = 0u;
  uint64_t mag = 0u;
  JNode *node;

  if (r->src[r->pos] == '-') {
    neg = 1;
    r->pos++;
  }
  start = r->pos;
  while (r->pos < r->len && digits < 18u && r->src[r->pos] >= '0' && r->src[r->pos] <= '9') {
    mag = mag * 10u + (uint64_t)(r->src[r->pos] - '0');
    digits++;
    r->pos++;
  }
  if (digits == 0u || (digits > 1u && r->src[start] == '0'))
    return jfail(r, "a number is not a small integer");
  if (r->pos < r->len) {
    char c = r->src[r->pos];
    if (c == '.' || c == 'e' || c == 'E' || (c >= '0' && c <= '9'))
      return jfail(r, "a number is not a small integer");
  }
  node = arena_alloc(r->arena, sizeof *node);
  if (node == NULL)
    return jfail(r, "arena limit reached");
  node->kind = J_INT;
  node->num = neg ? -(int64_t)mag : (int64_t)mag;
  return node;
}

static JNode *jvalue(JReader *r) {
  char c;
  jspace(r);
  if (r->depth >= SAT_DEPTH_LIMIT)
    return jfail(r, "the document is too deep");
  if (r->pos >= r->len)
    return jfail(r, "unexpected end of input");
  c = r->src[r->pos];
  if (c == '{')
    return jobj(r);
  if (c == '[')
    return jarr(r);
  if (c == '"') {
    const char *s = NULL;
    size_t slen = 0u;
    JNode *node;
    if (!jread_string(r, &s, &slen))
      return NULL;
    node = arena_alloc(r->arena, sizeof *node);
    if (node == NULL)
      return jfail(r, "arena limit reached");
    node->kind = J_STR;
    node->str = s;
    node->str_len = slen;
    return node;
  }
  if (c == '-' || (c >= '0' && c <= '9'))
    return jint(r);
  return jfail(r, "expected a value");
}

static JNode *json_parse(Arena *arena, const char *src, size_t len, SatErr *err) {
  JReader r;
  JNode *root;
  r.src = src;
  r.len = len;
  r.pos = 0u;
  r.depth = 0u;
  r.arena = arena;
  r.err = err;
  root = jvalue(&r);
  if (root == NULL)
    return NULL;
  jspace(&r);
  if (r.pos != r.len)
    return jfail(&r, "text follows the document");
  return root;
}

static const JNode *jget(const JNode *obj, const char *key) {
  size_t i;
  if (obj == NULL || obj->kind != J_OBJ)
    return NULL;
  for (i = 0; i < obj->count; i++) {
    if (strcmp(obj->keys[i], key) == 0)
      return obj->items[i];
  }
  return NULL;
}

/* ---- PLONKish and AIR checker ---- */

typedef enum {
  X_CONST,
  X_ADVICE,
  X_FIXED,
  X_INSTANCE,
  X_NEG,
  X_ADD,
  X_MUL
} SatExprKind;

typedef struct SatExpr SatExpr;
struct SatExpr {
  SatExprKind kind;
  SatVal val;
  uint32_t col;
  int64_t rot;
  const SatExpr *a;
  const SatExpr *b;
};

typedef struct {
  SatVal *v;
  uint32_t len;
} SatCol;

typedef struct {
  SatField field;
  const char *cname;
  Arena *arena;
  SatErr *err;
  uint32_t n;
  uint32_t rows;
  uint32_t counts[3]; /* 0=advice, 1=fixed, 2=instance */
  SatCol *cols[3];
} SatState;

static const char *const BUNDLE_KEYS[] = {"trustee-plonkish", "field", "circuits"};
static const char *const ENTRY_KEYS[] = {"circuit", "witness"};
static const char *const CIRCUIT_KEYS[] = {
  "name", "field", "k", "rows", "advice", "fixed", "instance",
  "gates", "lookups", "copies", "fixed_values", "public"
};
static const char *const WITNESS_KEYS[] = {"name", "advice", "instance"};
static const char *const GATE_KEYS[] = {"name", "polys"};
static const char *const LOOKUP_KEYS[] = {"name", "inputs", "tables"};
static const char *const CELL_KEYS[] = {"col", "index", "row"};
static const char *const COL_KINDS[3] = {"advice", "fixed", "instance"};
static const char *const AIR_BUNDLE_KEYS[] = {"trustee-air", "field", "circuits"};
static const char *const AIR_CIRCUIT_KEYS[] = {
  "name", "field", "k", "rows", "trace_width", "fixed", "instance",
  "public", "boundaries", "transitions", "fixed_values"
};
static const char *const AIR_WITNESS_KEYS[] = {"name", "trace", "instance"};
static const char *const AIR_BDY_PUB_KEYS[] = {"col", "row", "pub"};
static const char *const AIR_BDY_VAL_KEYS[] = {"col", "row", "val"};

static int want_keys(SatErr *err, const char *cname, const char *where,
                     const JNode *obj, const char *const *allowed, size_t nkeys) {
  size_t i;
  size_t j;
  if (obj == NULL || obj->kind != J_OBJ)
    return sat_cir_fail(err, cname, "SAT_IR", "%s: expected an object", where);
  for (i = 0; i < obj->count; i++) {
    int found = 0;
    for (j = 0; j < nkeys; j++) {
      if (strcmp(obj->keys[i], allowed[j]) == 0) {
        found = 1;
        break;
      }
    }
    if (!found)
      return sat_cir_fail(err, cname, "SAT_IR", "%s: an object has an unknown key '%s'", where, obj->keys[i]);
  }
  if (obj->count != nkeys)
    return sat_cir_fail(err, cname, "SAT_IR", "%s: an object has missing or extra keys", where);
  return 1;
}

static int want_int(SatErr *err, const char *cname, const JNode *obj,
                    const char *key, int64_t lo, int64_t hi, int64_t *out) {
  const JNode *v = jget(obj, key);
  if (v == NULL || v->kind != J_INT || v->num < lo || v->num > hi)
    return sat_cir_fail(err, cname, "SAT_IR", "%s: missing, or not an integer in range", key);
  if (out != NULL)
    *out = v->num;
  return 1;
}

static int read_columns(SatState *s, const JNode *node, const char *where,
                        uint32_t col_count, uint32_t min_len, uint32_t max_len,
                        SatCol **out) {
  SatCol *cols = NULL;
  uint32_t c;
  uint32_t r;

  if (node == NULL || node->kind != J_ARR)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: missing, or not a list", where);
  if (node->count != (size_t)col_count)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: the number of columns is wrong", where);
  if (col_count > 0u) {
    cols = arena_alloc(s->arena, (size_t)col_count * sizeof *cols);
    if (cols == NULL)
      return sat_fail(s->err, "SAT_JSON", "arena limit reached");
  }
  for (c = 0; c < col_count; c++) {
    const JNode *cn = node->items[c];
    if (cn->kind != J_ARR)
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a column is not a list", where);
    if (cn->count < (size_t)min_len || cn->count > (size_t)max_len)
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a column has the wrong length", where);
    cols[c].len = (uint32_t)cn->count;
    cols[c].v = NULL;
    if (cn->count > 0u) {
      cols[c].v = arena_alloc(s->arena, cn->count * sizeof *cols[c].v);
      if (cols[c].v == NULL)
        return sat_fail(s->err, "SAT_JSON", "arena limit reached");
      for (r = 0; r < (uint32_t)cn->count; r++) {
        const JNode *it = cn->items[r];
        if (it->kind != J_STR || !sat_val_parse(s->field, &cols[c].v[r], it->str, it->str_len))
          return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a value is not a canonical hex field element", where);
      }
    }
  }
  *out = cols;
  return 1;
}
static SatVal col_value(const SatCol *col, uint32_t row) {
  if (row < col->len)
    return col->v[row];
  return sat_val_zero();
}

static const SatExpr *read_expr(SatState *s, const JNode *node, const char *where, uint32_t depth) {
  const char *key;
  const JNode *val;
  SatExpr *x;

  if (depth >= SAT_DEPTH_LIMIT) {
    sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: expression exceeds depth limit", where);
    return NULL;
  }
  if (node == NULL || node->kind != J_OBJ || node->count != 1u) {
    sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: an EXPR is not an object with one key", where);
    return NULL;
  }
  x = arena_alloc(s->arena, sizeof *x);
  if (x == NULL) {
    sat_fail(s->err, "SAT_JSON", "arena limit reached");
    return NULL;
  }
  key = node->keys[0];
  val = node->items[0];
  if (strcmp(key, "c") == 0) {
    if (val->kind != J_STR || !sat_val_parse(s->field, &x->val, val->str, val->str_len)) {
      sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a value is not a canonical hex field element", where);
      return NULL;
    }
    x->kind = X_CONST;
    return x;
  }
  if (strcmp(key, "a") == 0 || strcmp(key, "f") == 0 || strcmp(key, "i") == 0) {
    unsigned kind_idx = key[0] == 'a' ? 0u : (key[0] == 'f' ? 1u : 2u);
    int64_t col_i;
    int64_t rot_i;
    if (val->kind != J_ARR || val->count != 2u ||
        val->items[0]->kind != J_INT || val->items[1]->kind != J_INT) {
      sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a column reference is not [COL, ROT] with a known COL", where);
      return NULL;
    }
    col_i = val->items[0]->num;
    rot_i = val->items[1]->num;
    if (col_i < 0 || col_i >= (int64_t)s->counts[kind_idx]) {
      sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a column reference is not [COL, ROT] with a known COL", where);
      return NULL;
    }
    if (rot_i < (int64_t)INT32_MIN || rot_i > (int64_t)INT32_MAX) {
      sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a rotation is not a 32-bit integer", where);
      return NULL;
    }
    x->kind = kind_idx == 0u ? X_ADVICE : (kind_idx == 1u ? X_FIXED : X_INSTANCE);
    x->col = (uint32_t)col_i;
    x->rot = rot_i;
    return x;
  }
  if (strcmp(key, "-") == 0) {
    x->kind = X_NEG;
    x->a = read_expr(s, val, where, depth + 1u);
    return x->a == NULL ? NULL : x;
  }
  if (strcmp(key, "+") == 0 || strcmp(key, "*") == 0) {
    if (val->kind != J_ARR || val->count != 2u) {
      sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: binary EXPR expects 2 operands", where);
      return NULL;
    }
    x->kind = key[0] == '+' ? X_ADD : X_MUL;
    x->a = read_expr(s, val->items[0], where, depth + 1u);
    if (x->a == NULL)
      return NULL;
    x->b = read_expr(s, val->items[1], where, depth + 1u);
    return x->b == NULL ? NULL : x;
  }
  sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: an EXPR has an unknown form", where);
  return NULL;
}

static SatVal eval_expr(const SatState *s, const SatExpr *x, uint32_t row) {
  SatVal va;
  SatVal vb;
  SatVal out;
  int64_t n = (int64_t)s->n;
  int64_t at;
  switch (x->kind) {
    case X_CONST:
      return x->val;
    case X_ADVICE:
      at = ((int64_t)row + (x->rot % n) + n) % n;
      return col_value(&s->cols[0][x->col], (uint32_t)at);
    case X_FIXED:
      at = ((int64_t)row + (x->rot % n) + n) % n;
      return col_value(&s->cols[1][x->col], (uint32_t)at);
    case X_INSTANCE:
      at = ((int64_t)row + (x->rot % n) + n) % n;
      return col_value(&s->cols[2][x->col], (uint32_t)at);
    case X_NEG:
      va = eval_expr(s, x->a, row);
      sat_val_neg(s->field, &out, &va);
      return out;
    case X_ADD:
      va = eval_expr(s, x->a, row);
      vb = eval_expr(s, x->b, row);
      sat_val_add(s->field, &out, &va, &vb);
      return out;
    case X_MUL:
      va = eval_expr(s, x->a, row);
      vb = eval_expr(s, x->b, row);
      sat_val_mul(s->field, &out, &va, &vb);
      return out;
  }
  return sat_val_zero();
}

static int check_polys(SatState *s, const JNode *list, const char *where,
                       const char *code, const char *label) {
  size_t gi;
  size_t pi;
  uint32_t row;

  if (list == NULL || list->kind != J_ARR)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: missing, or not a list", where);
  for (gi = 0; gi < list->count; gi++) {
    const JNode *g = list->items[gi];
    const JNode *gname;
    const JNode *polys;
    if (!want_keys(s->err, s->cname, where, g, GATE_KEYS, 2u))
      return 0;
    gname = jget(g, "name");
    polys = jget(g, "polys");
    if (gname == NULL || gname->kind != J_STR || gname->str_len == 0u)
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a %s has no name", where, label);
    if (polys == NULL || polys->kind != J_ARR || polys->count == 0u)
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "%s: a %s has no polynomials", where, label);
    for (pi = 0; pi < polys->count; pi++) {
      const SatExpr *ex = read_expr(s, polys->items[pi], where, 0u);
      if (ex == NULL)
        return 0;
      for (row = 0; row < s->n; row++) {
        SatVal v = eval_expr(s, ex, row);
        if (!sat_val_is_zero(&v)) {
          char hex[SAT_FE_TEXT_MAX];
          sat_val_to_hex(s->field, hex, &v);
          return sat_cir_fail(s->err, s->cname, code,
                              "%s %s poly %u is %s on row %u",
                              label, gname->str, (unsigned)pi, hex, (unsigned)row);
        }
      }
    }
  }
  return 1;
}

static int check_table_expr(SatState *s, const SatExpr *x, uint8_t used_table[SAT_COLUMNS_MAX]) {
  switch (x->kind) {
    case X_CONST:
      return 1;
    case X_FIXED:
      used_table[x->col] = 1u;
      return 1;
    case X_ADVICE:
    case X_INSTANCE:
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "lookups: tables must use fixed columns only");
    case X_NEG:
      return check_table_expr(s, x->a, used_table);
    case X_ADD:
    case X_MUL:
      return check_table_expr(s, x->a, used_table) && check_table_expr(s, x->b, used_table);
  }
  return 0;
}

static size_t sat_cmp_width;

static int sat_tuple_cmp(const void *pa, const void *pb) {
  const SatVal *a = (const SatVal *)pa;
  const SatVal *b = (const SatVal *)pb;
  size_t i;
  for (i = 0; i < sat_cmp_width; i++) {
    int c = sat_val_cmp(&a[i], &b[i]);
    if (c != 0)
      return c;
  }
  return 0;
}

static int check_lookups(SatState *s, const JNode *lookups, uint8_t used_table[SAT_COLUMNS_MAX]) {
  size_t li;

  if (lookups == NULL || lookups->kind != J_ARR)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "lookups: missing, or not a list");
  for (li = 0; li < lookups->count; li++) {
    const JNode *lk = lookups->items[li];
    const JNode *lname;
    const JNode *inputs;
    const JNode *tables;
    const SatExpr **in_ex;
    const SatExpr **tb_ex;
    SatVal *tbuf = NULL;
    SatVal *ibuf = NULL;
    size_t width;
    size_t k;
    size_t tuple_bytes;
    uint32_t row;

    if (!want_keys(s->err, s->cname, "lookups", lk, LOOKUP_KEYS, 3u))
      return 0;
    lname = jget(lk, "name");
    inputs = jget(lk, "inputs");
    tables = jget(lk, "tables");
    if (lname == NULL || lname->kind != J_STR || lname->str_len == 0u ||
        inputs == NULL || inputs->kind != J_ARR ||
        tables == NULL || tables->kind != J_ARR ||
        inputs->count == 0u || inputs->count != tables->count)
      return sat_cir_fail(s->err, s->cname, "SAT_IR",
                          "lookups: a lookup needs a name and inputs and tables of one length");

    width = inputs->count;
    in_ex = arena_alloc(s->arena, width * sizeof *in_ex);
    tb_ex = arena_alloc(s->arena, width * sizeof *tb_ex);
    if (in_ex == NULL || tb_ex == NULL)
      return sat_fail(s->err, "SAT_JSON", "arena limit reached");
    for (k = 0; k < width; k++) {
      in_ex[k] = read_expr(s, inputs->items[k], "lookups", 0u);
      if (in_ex[k] == NULL)
        return 0;
      tb_ex[k] = read_expr(s, tables->items[k], "lookups", 0u);
      if (tb_ex[k] == NULL)
        return 0;
      if (!check_table_expr(s, tb_ex[k], used_table))
        return 0;
    }

    if (width > SAT_LOOKUP_MEM_MAX / sizeof(SatVal) ||
        (size_t)s->n > SAT_LOOKUP_MEM_MAX / (width * sizeof(SatVal)))
      return sat_fail(s->err, "SAT_JSON", "lookup table exceeds memory limit");
    tuple_bytes = width * sizeof(SatVal);
    tbuf = malloc((size_t)s->n * tuple_bytes);
    ibuf = malloc(tuple_bytes);
    if (tbuf == NULL || ibuf == NULL) {
      free(tbuf);
      free(ibuf);
      return sat_fail(s->err, "SAT_JSON", "arena limit reached");
    }

    for (row = 0; row < s->n; row++) {
      SatVal *dst = tbuf + (size_t)row * width;
      for (k = 0; k < width; k++)
        dst[k] = eval_expr(s, tb_ex[k], row);
    }
    sat_cmp_width = width;
    qsort(tbuf, (size_t)s->n, tuple_bytes, sat_tuple_cmp);

    for (row = 0; row < s->n; row++) {
      for (k = 0; k < width; k++)
        ibuf[k] = eval_expr(s, in_ex[k], row);
      if (bsearch(ibuf, tbuf, (size_t)s->n, tuple_bytes, sat_tuple_cmp) == NULL) {
        free(tbuf);
        free(ibuf);
        return sat_cir_fail(s->err, s->cname, "SAT_LOOKUP",
                            "lookup %s fails on row %u", lname->str, (unsigned)row);
      }
    }
    free(tbuf);
    free(ibuf);
  }
  return 1;
}

static int read_cell(SatState *s, const JNode *node, unsigned *out_kind,
                     uint32_t *out_idx, uint32_t *out_row) {
  const JNode *col_n;
  unsigned kind;
  int64_t idx_i;
  int64_t row_i;
  uint32_t limit;

  if (!want_keys(s->err, s->cname, "copies", node, CELL_KEYS, 3u))
    return 0;
  col_n = jget(node, "col");
  if (col_n == NULL || col_n->kind != J_STR)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "copies: a cell has no known col");
  if (strcmp(col_n->str, "advice") == 0)
    kind = 0u;
  else if (strcmp(col_n->str, "fixed") == 0)
    kind = 1u;
  else if (strcmp(col_n->str, "instance") == 0)
    kind = 2u;
  else
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "copies: a cell has no known col");

  if (!want_int(s->err, s->cname, node, "index", 0, (int64_t)s->counts[kind] - 1, &idx_i))
    return 0;
  limit = kind == 2u ? (s->n - SAT_PLONKISH_BLINDING) : s->rows;
  if (!want_int(s->err, s->cname, node, "row", 0, (int64_t)limit - 1, &row_i))
    return 0;
  *out_kind = kind;
  *out_idx = (uint32_t)idx_i;
  *out_row = (uint32_t)row_i;
  return 1;
}

static int check_copies(SatState *s, const JNode *copies) {
  size_t ci;
  if (copies == NULL || copies->kind != J_ARR)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "copies: missing, or not a list");
  for (ci = 0; ci < copies->count; ci++) {
    const JNode *pair = copies->items[ci];
    unsigned ka;
    unsigned kb;
    uint32_t ia;
    uint32_t ib;
    uint32_t ra;
    uint32_t rb;
    SatVal va;
    SatVal vb;
    if (pair->kind != J_ARR || pair->count != 2u)
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "copies: a copy is not a pair of cells");
    if (!read_cell(s, pair->items[0], &ka, &ia, &ra) ||
        !read_cell(s, pair->items[1], &kb, &ib, &rb))
      return 0;
    va = col_value(&s->cols[ka][ia], ra);
    vb = col_value(&s->cols[kb][ib], rb);
    if (!sat_val_eq(&va, &vb))
      return sat_cir_fail(s->err, s->cname, "SAT_COPY",
                          "copy %u joins two cells with different values", (unsigned)ci);
  }
  return 1;
}

static int check_plonkish_entry(const JNode *entry, SatField field, const char *field_str,
                                SatErr *err) {
  const JNode *c;
  const JNode *w;
  const JNode *cname_n;
  const JNode *wname_n;
  const JNode *cfield_n;
  Arena cir_arena;
  SatState s;
  int64_t k_i;
  int64_t rows_i;
  int64_t pub_i;
  int64_t cnt_i;
  uint32_t headroom;
  uint8_t used_table[SAT_COLUMNS_MAX];
  unsigned i;
  int ok = 0;

  if (!want_keys(err, NULL, "entry", entry, ENTRY_KEYS, 2u))
    return 0;
  c = jget(entry, "circuit");
  w = jget(entry, "witness");
  if (!want_keys(err, NULL, "circuit", c, CIRCUIT_KEYS, 12u))
    return 0;
  if (!want_keys(err, NULL, "witness", w, WITNESS_KEYS, 3u))
    return 0;

  cname_n = jget(c, "name");
  wname_n = jget(w, "name");
  if (cname_n == NULL || cname_n->kind != J_STR || cname_n->str_len == 0u ||
      wname_n == NULL || wname_n->kind != J_STR || wname_n->str_len == 0u ||
      strcmp(cname_n->str, wname_n->str) != 0)
    return sat_fail(err, "SAT_IR", "name: circuit and witness do not have one nonempty name");

  memset(&s, 0, sizeof s);
  arena_init(&cir_arena, SAT_ARENA_LIMIT);
  s.field = field;
  s.cname = cname_n->str;
  s.arena = &cir_arena;
  s.err = err;

  cfield_n = jget(c, "field");
  if (cfield_n == NULL || cfield_n->kind != J_STR || strcmp(cfield_n->str, field_str) != 0) {
    sat_cir_fail(err, s.cname, "SAT_IR", "field: circuit field does not match bundle field '%s'", field_str);
    goto done;
  }

  if (!want_int(err, s.cname, c, "k", 1, (int64_t)SAT_K_MAX, &k_i))
    goto done;
  s.n = 1u << (unsigned)k_i;
  if (s.n <= SAT_PLONKISH_BLINDING) {
    sat_cir_fail(err, s.cname, "SAT_IR", "k: domain size %u does not fit %u blinding rows",
                 (unsigned)s.n, (unsigned)SAT_PLONKISH_BLINDING);
    goto done;
  }
  headroom = s.n - SAT_PLONKISH_BLINDING;
  if (!want_int(err, s.cname, c, "rows", 0, (int64_t)headroom, &rows_i))
    goto done;
  s.rows = (uint32_t)rows_i;

  for (i = 0; i < 3u; i++) {
    if (!want_int(err, s.cname, c, COL_KINDS[i], 0, (int64_t)SAT_COLUMNS_MAX, &cnt_i))
      goto done;
    s.counts[i] = (uint32_t)cnt_i;
  }
  if (!want_int(err, s.cname, c, "public", 0, (int64_t)headroom, &pub_i))
    goto done;
  if (s.counts[2] == 0u && pub_i > 0) {
    sat_cir_fail(err, s.cname, "SAT_IR", "public: public inputs need instance column 0");
    goto done;
  }

  if (!read_columns(&s, jget(c, "fixed_values"), "fixed_values", s.counts[1], s.rows, headroom, &s.cols[1]))
    goto done;
  if (!read_columns(&s, jget(w, "advice"), "advice", s.counts[0], s.rows, s.rows, &s.cols[0]))
    goto done;
  if (!read_columns(&s, jget(w, "instance"), "instance", s.counts[2], 0u, headroom, &s.cols[2]))
    goto done;
  if (s.counts[2] > 0u && s.cols[2][0].len != (uint32_t)pub_i) {
    sat_cir_fail(err, s.cname, "SAT_IR", "instance: instance column 0 does not have public values");
    goto done;
  }

  if (!check_polys(&s, jget(c, "gates"), "gates", "SAT_GATE", "gate"))
    goto done;

  memset(used_table, 0, sizeof used_table);
  if (!check_lookups(&s, jget(c, "lookups"), used_table))
    goto done;

  for (i = 0; i < s.counts[1]; i++) {
    if (s.cols[1][i].len > s.rows && !used_table[i]) {
      sat_cir_fail(err, s.cname, "SAT_IR", "fixed_values: only table columns may exceed rows");
      goto done;
    }
  }

  if (!check_copies(&s, jget(c, "copies")))
    goto done;

  ok = 1;
done:
  arena_release(&cir_arena);
  return ok;
}

static int check_boundaries(SatState *s, const JNode *bdys, uint32_t pub_count) {
  size_t bi;

  if (bdys == NULL || bdys->kind != J_ARR)
    return sat_cir_fail(s->err, s->cname, "SAT_IR", "boundaries: missing, or not a list");
  for (bi = 0; bi < bdys->count; bi++) {
    const JNode *b = bdys->items[bi];
    int has_pub;
    int has_val;
    int64_t col_i;
    int64_t row_i;
    SatVal got;
    SatVal want;

    if (b == NULL || b->kind != J_OBJ)
      return sat_cir_fail(s->err, s->cname, "SAT_IR", "boundaries: expected an object");
    has_pub = jget(b, "pub") != NULL;
    has_val = jget(b, "val") != NULL;
    if (has_pub == has_val)
      return sat_cir_fail(s->err, s->cname, "SAT_IR",
                          "boundaries: expected exact keys col, row and one of pub or val");
    if (!want_keys(s->err, s->cname, "boundaries", b,
                   has_pub ? AIR_BDY_PUB_KEYS : AIR_BDY_VAL_KEYS, 3u))
      return 0;
    if (!want_int(s->err, s->cname, b, "col", 0, (int64_t)s->counts[0] - 1, &col_i))
      return 0;
    if (!want_int(s->err, s->cname, b, "row", 0, (int64_t)s->rows - 1, &row_i))
      return 0;
    if (has_pub) {
      int64_t pub_i;
      if (!want_int(s->err, s->cname, b, "pub", 0, (int64_t)pub_count - 1, &pub_i))
        return 0;
      want = col_value(&s->cols[2][0], (uint32_t)pub_i);
    } else {
      const JNode *vn = jget(b, "val");
      if (vn == NULL || vn->kind != J_STR || !sat_val_parse(s->field, &want, vn->str, vn->str_len))
        return sat_cir_fail(s->err, s->cname, "SAT_IR",
                            "boundaries: val is not a canonical hex field element");
    }
    got = col_value(&s->cols[0][col_i], (uint32_t)row_i);
    if (!sat_val_eq(&got, &want)) {
      char got_hex[SAT_FE_TEXT_MAX];
      char want_hex[SAT_FE_TEXT_MAX];
      sat_val_to_hex(s->field, got_hex, &got);
      sat_val_to_hex(s->field, want_hex, &want);
      return sat_cir_fail(s->err, s->cname, "SAT_BOUNDARY",
                          "boundary %u at col %u row %u is %s, want %s",
                          (unsigned)bi, (unsigned)col_i, (unsigned)row_i,
                          got_hex, want_hex);
    }
  }
  return 1;
}

static int check_air_entry(const JNode *entry, SatErr *err) {
  const JNode *c;
  const JNode *w;
  const JNode *cname_n;
  const JNode *wname_n;
  const JNode *cfield_n;
  Arena cir_arena;
  SatState s;
  int64_t k_i;
  int64_t rows_i;
  int64_t cnt_i;
  int64_t pub_i;
  int ok = 0;

  if (!want_keys(err, NULL, "entry", entry, ENTRY_KEYS, 2u))
    return 0;
  c = jget(entry, "circuit");
  w = jget(entry, "witness");
  if (!want_keys(err, NULL, "circuit", c, AIR_CIRCUIT_KEYS, 11u))
    return 0;
  if (!want_keys(err, NULL, "witness", w, AIR_WITNESS_KEYS, 3u))
    return 0;

  cname_n = jget(c, "name");
  wname_n = jget(w, "name");
  if (cname_n == NULL || cname_n->kind != J_STR || cname_n->str_len == 0u ||
      wname_n == NULL || wname_n->kind != J_STR || wname_n->str_len == 0u ||
      strcmp(cname_n->str, wname_n->str) != 0)
    return sat_fail(err, "SAT_IR", "name: circuit and witness do not have one nonempty name");

  memset(&s, 0, sizeof s);
  arena_init(&cir_arena, SAT_ARENA_LIMIT);
  s.field = SAT_F_GOLDILOCKS;
  s.cname = cname_n->str;
  s.arena = &cir_arena;
  s.err = err;

  cfield_n = jget(c, "field");
  if (cfield_n == NULL || cfield_n->kind != J_STR || strcmp(cfield_n->str, "goldilocks") != 0) {
    sat_cir_fail(err, s.cname, "SAT_IR", "field: circuit field does not match bundle field 'goldilocks'");
    goto done;
  }

  if (!want_int(err, s.cname, c, "k", 1, (int64_t)SAT_K_MAX, &k_i))
    goto done;
  s.n = 1u << (unsigned)k_i;
  if (!want_int(err, s.cname, c, "rows", (int64_t)s.n, (int64_t)s.n, &rows_i))
    goto done;
  s.rows = (uint32_t)rows_i;

  if (!want_int(err, s.cname, c, "trace_width", 1, (int64_t)SAT_COLUMNS_MAX, &cnt_i))
    goto done;
  s.counts[0] = (uint32_t)cnt_i;
  if (!want_int(err, s.cname, c, "fixed", 0, (int64_t)SAT_COLUMNS_MAX, &cnt_i))
    goto done;
  s.counts[1] = (uint32_t)cnt_i;
  if (!want_int(err, s.cname, c, "instance", 0, (int64_t)SAT_COLUMNS_MAX, &cnt_i))
    goto done;
  s.counts[2] = (uint32_t)cnt_i;

  if (!want_int(err, s.cname, c, "public", 0, (int64_t)s.n, &pub_i))
    goto done;
  if (s.counts[2] == 0u && pub_i > 0) {
    sat_cir_fail(err, s.cname, "SAT_IR", "public: public inputs need instance column 0");
    goto done;
  }

  if (!read_columns(&s, jget(c, "fixed_values"), "fixed_values", s.counts[1], s.rows, s.rows, &s.cols[1]))
    goto done;
  if (!read_columns(&s, jget(w, "trace"), "trace", s.counts[0], s.rows, s.rows, &s.cols[0]))
    goto done;
  if (!read_columns(&s, jget(w, "instance"), "instance", s.counts[2], 0u, s.rows, &s.cols[2]))
    goto done;
  if (s.counts[2] > 0u && s.cols[2][0].len != (uint32_t)pub_i) {
    sat_cir_fail(err, s.cname, "SAT_IR", "instance: instance column 0 does not have public values");
    goto done;
  }

  if (!check_boundaries(&s, jget(c, "boundaries"), (uint32_t)pub_i))
    goto done;
  if (!check_polys(&s, jget(c, "transitions"), "transitions", "SAT_TRANSITION", "transition"))
    goto done;

  ok = 1;
done:
  arena_release(&cir_arena);
  return ok;
}

static int check_bundle_kind(const JNode *root, const char *const *keys,
                             const char *fmt_key, const char *field_name,
                             int is_plonkish, size_t *out_count, SatErr *err) {
  const JNode *field_n;
  const JNode *circuits;
  size_t i;

  if (!want_keys(err, NULL, "bundle", root, keys, 3u))
    return 0;
  if (!want_int(err, NULL, root, fmt_key, 1, 1, NULL))
    return 0;
  field_n = jget(root, "field");
  if (field_n == NULL || field_n->kind != J_STR || strcmp(field_n->str, field_name) != 0)
    return sat_fail(err, "SAT_IR", "field: expected '%s'", field_name);
  circuits = jget(root, "circuits");
  if (circuits == NULL || circuits->kind != J_ARR ||
      circuits->count == 0u || circuits->count > SAT_CIRCUITS_MAX)
    return sat_fail(err, "SAT_IR", "circuits: expected a list of 1..%u entries", (unsigned)SAT_CIRCUITS_MAX);
  for (i = 0; i < circuits->count; i++) {
    int ok = is_plonkish
        ? check_plonkish_entry(circuits->items[i], SAT_F_BN254, field_name, err)
        : check_air_entry(circuits->items[i], err);
    if (!ok)
      return 0;
  }
  *out_count = circuits->count;
  return 1;
}

static int check_bundle(const JNode *root, size_t *out_count, SatErr *err) {
  int has_plonkish;
  int has_air;

  if (root == NULL || root->kind != J_OBJ)
    return sat_fail(err, "SAT_IR", "bundle: expected an object");
  has_plonkish = jget(root, "trustee-plonkish") != NULL;
  has_air = jget(root, "trustee-air") != NULL;
  if (has_plonkish == has_air)
    return sat_fail(err, "SAT_IR", "bundle: expected one format key");
  if (has_plonkish)
    return check_bundle_kind(root, BUNDLE_KEYS, "trustee-plonkish", "bn254-fr", 1, out_count, err);
  return check_bundle_kind(root, AIR_BUNDLE_KEYS, "trustee-air", "goldilocks", 0, out_count, err);
}

static char *read_file_all(const char *path, size_t *out_len, SatErr *err) {
  FILE *f = fopen(path, "rb");
  char *buf = NULL;
  size_t len = 0u;
  size_t cap = 4096u;
  if (f == NULL) {
    sat_fail(err, "SAT_JSON", "cannot open %s", path);
    return NULL;
  }
  buf = malloc(cap);
  if (buf == NULL) {
    fclose(f);
    sat_fail(err, "SAT_JSON", "arena limit reached");
    return NULL;
  }
  for (;;) {
    size_t got;
    if (len == cap) {
      size_t ncap = cap * 2u;
      char *nb;
      if (ncap > SAT_FILE_MAX + 1u)
        ncap = SAT_FILE_MAX + 1u;
      if (ncap <= cap) {
        free(buf);
        fclose(f);
        sat_fail(err, "SAT_JSON", "%s exceeds %lu bytes", path, (unsigned long)SAT_FILE_MAX);
        return NULL;
      }
      nb = realloc(buf, ncap);
      if (nb == NULL) {
        free(buf);
        fclose(f);
        sat_fail(err, "SAT_JSON", "arena limit reached");
        return NULL;
      }
      buf = nb;
      cap = ncap;
    }
    got = fread(buf + len, 1u, cap - len, f);
    len += got;
    if (len > SAT_FILE_MAX) {
      free(buf);
      fclose(f);
      sat_fail(err, "SAT_JSON", "%s exceeds %lu bytes", path, (unsigned long)SAT_FILE_MAX);
      return NULL;
    }
    if (got == 0u) {
      if (ferror(f)) {
        free(buf);
        fclose(f);
        sat_fail(err, "SAT_JSON", "cannot read %s", path);
        return NULL;
      }
      break;
    }
  }
  fclose(f);
  *out_len = len;
  return buf;
}

int main(int argc, char **argv) {
  SatErr err;
  Arena doc_arena;
  char *src;
  size_t len = 0u;
  JNode *root;
  size_t count = 0u;
  int ok;

  if (argc != 2) {
    fprintf(stderr, "sattool: USAGE: sattool FILE (trustee-plonkish or trustee-air JSON)\n");
    return 2;
  }

  memset(&err, 0, sizeof err);
  src = read_file_all(argv[1], &len, &err);
  if (src == NULL) {
    fprintf(stderr, "sattool: %s: %s\n", err.code, err.msg);
    return 1;
  }

  arena_init(&doc_arena, SAT_ARENA_LIMIT);
  root = json_parse(&doc_arena, src, len, &err);
  free(src);
  if (root == NULL) {
    arena_release(&doc_arena);
    fprintf(stderr, "sattool: %s: %s\n", err.code, err.msg);
    return 1;
  }

  ok = check_bundle(root, &count, &err);
  arena_release(&doc_arena);
  if (!ok) {
    fprintf(stderr, "sattool: %s: %s\n", err.code, err.msg);
    return 1;
  }
  printf("ok: %lu circuits, %lu witnesses\n", (unsigned long)count, (unsigned long)count);
  return 0;
}
