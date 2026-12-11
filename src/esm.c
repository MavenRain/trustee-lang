/* The ES module back end of `langc build --esm OUT` (S5 U6, Q-S5-3,
   S5-DESIGN sec C).

   Values and operations:
   - Every IR word is an unsigned 256-bit BigInt in [0n, 2^256 - 1n].
   - `IR_OP_ADD` and `IR_OP_MUL` wrap modulo 2^64 (`BigInt.asUintN(64, ...)`).
   - `IR_OP_WORD_ADD` and `IR_OP_WORD_MUL` wrap modulo 2^256 (`tl_u256`).
   - `IR_OP_SUB` saturates at `0n` (`tl_sub`).
   - `IR_OP_DIV` and `IR_OP_MOD` guard zero divisor (`d === 0n ? 0n : a / d`).
   - `IR_OP_ADD_CARRY` and `IR_OP_MUL_CARRY` return `1n` when the 256-bit
     sum or product exceeds `2^64 - 1`, else `0n`.
   - `IR_OP_KECCAK` computes Ethereum Keccak-256 of two 32-byte big-endian
     words inside the module using 64-bit unsigned BigInt lanes.
   - Zero `throw`, zero unguarded `/` or `%`, zero bare number literals
     outside `BigInt.asUintN(64|256, ...)` and `new BigUint64Array(W)`. */
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esm.h"

enum {
  ESM_DEPTH_MAX = 256u,
  USE_U256 = 1u << 20,
  USE_DIRTY = 1u << 21
};

typedef struct {
  FILE *out;
  uint32_t uses;
} Writer;

static int put(Writer *w, const char *text) {
  return fputs(text, w->out) != EOF;
}

static int indent(Writer *w, unsigned level) {
  for (unsigned k = 0; k < level; k++) {
    if (!put(w, "  ")) return 0;
  }
  return 1;
}

static int put_js_string(Writer *w, const char *s) {
  if (!put(w, "\"")) return 0;
  for (; *s != '\0'; s++) {
    unsigned c = (unsigned char)*s;
    if (c >= 0x20u && c < 0x7Fu && c != '"' && c != '\\') {
      if (fputc((int)c, w->out) == EOF) return 0;
    } else {
      if (fprintf(w->out, "\\u%04x", c) <= 0) return 0;
    }
  }
  return put(w, "\"");
}

static int put_word(Writer *w, const unsigned char word[32]) {
  size_t i = 0;
  while (i < 31 && word[i] == 0) i++;
  if (i == 31 && word[31] == 0) return put(w, "0n");
  if (fprintf(w->out, "0x%x", (unsigned)word[i]) <= 0) return 0;
  for (i++; i < 32; i++) {
    if (fprintf(w->out, "%02x", (unsigned)word[i]) <= 0) return 0;
  }
  return put(w, "n");
}

static const char *scalar_abi_name(IrScalar t) {
  switch (t) {
    case IR_SCALAR_NAT: return "uint64";
    case IR_SCALAR_FLAG: return "bool";
    case IR_SCALAR_U256: return "uint256";
    case IR_SCALAR_ADDR: return "address";
    case IR_SCALAR_BYTES32: return "bytes32";
  }
  return "uint256";
}

static const char *dirty_bound(IrScalar t) {
  switch (t) {
    case IR_SCALAR_NAT: return "0xffffffffffffffffn";
    case IR_SCALAR_FLAG: return "1n";
    case IR_SCALAR_ADDR: return "0xffffffffffffffffffffffffffffffffffffffffn";
    case IR_SCALAR_U256:
    case IR_SCALAR_BYTES32: return NULL;
  }
  return NULL;
}

/* ---- scan and usage collection ---- */

static const char *scan_expr(Writer *w, const IrExpr *e, uint32_t locals, unsigned depth) {
  if (e == NULL) return "a missing expression";
  if (depth > ESM_DEPTH_MAX) return "an expression too deep";
  switch (e->kind) {
    case IR_EXPR_CONST:
      return NULL;
    case IR_EXPR_WORD:
      return e->word != NULL ? NULL : "a missing word";
    case IR_EXPR_LOCAL:
      return e->local < locals ? NULL : "a local out of the frame";
    case IR_EXPR_ENV:
      w->uses |= USE_U256;
      return NULL;
    case IR_EXPR_SLOAD:
      w->uses |= USE_U256;
      return scan_expr(w, e->left, locals, depth + 1u);
    case IR_EXPR_BINARY: {
      w->uses |= 1u << (unsigned)e->op;
      if (e->op == IR_OP_WORD_ADD || e->op == IR_OP_WORD_MUL) w->uses |= USE_U256;
      const char *why = scan_expr(w, e->left, locals, depth + 1u);
      return why != NULL ? why : scan_expr(w, e->right, locals, depth + 1u);
    }
    case IR_EXPR_LOAD:
      return "a heap load";
  }
  return "an unknown expression";
}

static const char *scan_block(Writer *w, IrBlock b, uint32_t locals, unsigned depth);

static const char *scan_fields(Writer *w, const IrStmt *st, uint32_t locals, unsigned depth) {
  for (size_t i = 0; i < st->field_count; i++) {
    const char *why = scan_expr(w, st->fields[i], locals, depth + 1u);
    if (why != NULL) return why;
  }
  return NULL;
}

static const char *scan_stmt(Writer *w, const IrStmt *st, uint32_t locals, unsigned depth) {
  const char *why = NULL;
  if (st == NULL) return "a missing statement";
  if (depth > ESM_DEPTH_MAX) return "a statement too deep";
  switch (st->kind) {
    case IR_STMT_SET:
      return st->local < locals ? scan_expr(w, st->expr, locals, depth + 1u) : "a local out of the frame";
    case IR_STMT_IF:
      why = scan_expr(w, st->expr, locals, depth + 1u);
      why = why != NULL ? why : scan_block(w, st->body, locals, depth + 1u);
      return why != NULL ? why : scan_block(w, st->otherwise, locals, depth + 1u);
    case IR_STMT_REPEAT:
      if (st->counter >= locals) return "a counter out of the frame";
      w->uses |= 1u << (unsigned)IR_OP_SUB;
      why = scan_expr(w, st->expr, locals, depth + 1u);
      return why != NULL ? why : scan_block(w, st->body, locals, depth + 1u);
    case IR_STMT_RETURN:
      return scan_expr(w, st->expr, locals, depth + 1u);
    case IR_STMT_SSTORE:
      why = scan_expr(w, st->expr, locals, depth + 1u);
      return why != NULL ? why : scan_expr(w, st->value, locals, depth + 1u);
    case IR_STMT_REFUSE:
    case IR_STMT_STOP:
      return NULL;
    case IR_STMT_LOG:
      if (st->name == NULL || (st->field_count > 0 && (st->fields == NULL || st->types == NULL))) {
        return "an incomplete event";
      }
      return scan_fields(w, st, locals, depth);
    case IR_STMT_CALL:
      if (st->name == NULL || st->fields == NULL ||
          !((strcmp(st->name, "transfer") == 0 && st->field_count == 2) ||
            (strcmp(st->name, "transferFrom") == 0 && st->field_count == 3))) {
        return "a token call that is not transfer or transferFrom";
      }
      why = scan_expr(w, st->expr, locals, depth + 1u);
      return why != NULL ? why : scan_fields(w, st, locals, depth);
    case IR_STMT_ALLOC:
      return "a heap block";
    case IR_STMT_WHILE:
      return "a while loop";
  }
  return "an unknown statement";
}

static const char *scan_block(Writer *w, IrBlock b, uint32_t locals, unsigned depth) {
  for (size_t i = 0; i < b.count; i++) {
    const char *why = scan_stmt(w, b.items[i], locals, depth);
    if (why != NULL) return why;
  }
  return NULL;
}

static int reserved_export(const char *s) {
  return strcmp(s, "initStorage") == 0 || strcmp(s, "__init") == 0 || strcmp(s, "__views") == 0;
}

static const char *scan_contract(Writer *w, const LowerContract *c) {
  for (size_t i = 0; i < c->prog.func_count; i++) {
    const IrFunc *fn = &c->prog.funcs[i];
    if (fn->local_count < fn->param_count) return "a frame too large";
    if (fn->name == NULL || reserved_export(fn->name)) return "an entry name that the module reserves";
    if (fn->param_count > 0) w->uses |= USE_U256;
    for (size_t k = 0; k < fn->param_count; k++) {
      if (dirty_bound(fn->params[k]) != NULL) w->uses |= USE_DIRTY;
    }
    const char *why = scan_block(w, fn->body, fn->local_count, 0u);
    if (why != NULL) return why;
  }
  return NULL;
}

/* ---- usage-driven helpers ---- */

static int emit_keccak_helper(Writer *w) {
  return put(w,
             "\nconst TL_RC = [\n"
             "  0x0000000000000001n, 0x0000000000008082n, 0x800000000000808an, 0x8000000080008000n,\n"
             "  0x000000000000808bn, 0x0000000080000001n, 0x8000000080008081n, 0x8000000000008009n,\n"
             "  0x000000000000008an, 0x0000000000000088n, 0x0000000080008009n, 0x000000008000000an,\n"
             "  0x000000008000808bn, 0x800000000000008bn, 0x8000000000008089n, 0x8000000000008003n,\n"
             "  0x8000000000008002n, 0x8000000000000080n, 0x000000000000800an, 0x800000008000000an,\n"
             "  0x8000000080008081n, 0x8000000000008080n, 0x0000000080000001n, 0x8000000080008008n,\n"
             "];\n"
             "const TL_ROT = [\n"
             "  1n, 3n, 6n, 10n, 15n, 21n, 28n, 36n, 45n, 55n, 2n, 14n,\n"
             "  27n, 41n, 56n, 8n, 25n, 43n, 62n, 18n, 39n, 61n, 20n, 44n,\n"
             "];\n"
             "const TL_PI = [\n"
             "  10n, 7n, 11n, 17n, 18n, 3n, 5n, 16n, 8n, 21n, 24n, 4n,\n"
             "  15n, 23n, 19n, 13n, 12n, 2n, 20n, 14n, 22n, 9n, 6n, 1n,\n"
             "];\n"
             "const TL_M1 = [4n, 0n, 1n, 2n, 3n];\n"
             "const TL_P1 = [1n, 2n, 3n, 4n, 0n];\n"
             "const TL_P2 = [2n, 3n, 4n, 0n, 1n];\n"
             "\nfunction tl_bswap64(x) {\n"
             "  return ((x & 0xffn) << 56n) |\n"
             "    ((x & 0xff00n) << 40n) |\n"
             "    ((x & 0xff0000n) << 24n) |\n"
             "    ((x & 0xff000000n) << 8n) |\n"
             "    ((x >> 8n) & 0xff000000n) |\n"
             "    ((x >> 24n) & 0xff0000n) |\n"
             "    ((x >> 40n) & 0xff00n) |\n"
             "    ((x >> 56n) & 0xffn);\n"
             "}\n"
             "\nfunction tl_rotl64(x, k) {\n"
             "  return BigInt.asUintN(64, (x << k) | (x >> (64n - k)));\n"
             "}\n"
             "\nfunction tl_keccak2(a, b) {\n"
             "  const s = new BigUint64Array(25);\n"
             "  const c = new BigUint64Array(5);\n"
             "  const row = new BigUint64Array(5);\n"
             "  s[0n] = tl_bswap64(BigInt.asUintN(64, a >> 192n));\n"
             "  s[1n] = tl_bswap64(BigInt.asUintN(64, a >> 128n));\n"
             "  s[2n] = tl_bswap64(BigInt.asUintN(64, a >> 64n));\n"
             "  s[3n] = tl_bswap64(BigInt.asUintN(64, a));\n"
             "  s[4n] = tl_bswap64(BigInt.asUintN(64, b >> 192n));\n"
             "  s[5n] = tl_bswap64(BigInt.asUintN(64, b >> 128n));\n"
             "  s[6n] = tl_bswap64(BigInt.asUintN(64, b >> 64n));\n"
             "  s[7n] = tl_bswap64(BigInt.asUintN(64, b));\n"
             "  s[8n] = 1n;\n"
             "  s[16n] = 0x8000000000000000n;\n"
             "  for (let r = 0n; r < 24n; r += 1n) {\n"
             "    for (let x = 0n; x < 5n; x += 1n) {\n"
             "      c[x] = s[x] ^ s[x + 5n] ^ s[x + 10n] ^ s[x + 15n] ^ s[x + 20n];\n"
             "    }\n"
             "    for (let x = 0n; x < 5n; x += 1n) {\n"
             "      const t = c[TL_M1[x]] ^ tl_rotl64(c[TL_P1[x]], 1n);\n"
             "      for (let y = 0n; y < 25n; y += 5n) s[y + x] ^= t;\n"
             "    }\n"
             "    let cur = s[1n];\n"
             "    for (let i = 0n; i < 24n; i += 1n) {\n"
             "      const idx = TL_PI[i];\n"
             "      const nxt = s[idx];\n"
             "      s[idx] = tl_rotl64(cur, TL_ROT[i]);\n"
             "      cur = nxt;\n"
             "    }\n"
             "    for (let y = 0n; y < 25n; y += 5n) {\n"
             "      for (let x = 0n; x < 5n; x += 1n) row[x] = s[y + x];\n"
             "      for (let x = 0n; x < 5n; x += 1n) {\n"
             "        s[y + x] = row[x] ^ ((row[TL_P1[x]] ^ 0xffffffffffffffffn) & row[TL_P2[x]]);\n"
             "      }\n"
             "    }\n"
             "    s[0n] ^= TL_RC[r];\n"
             "  }\n"
             "  return (tl_bswap64(s[0n]) << 192n) |\n"
             "    (tl_bswap64(s[1n]) << 128n) |\n"
             "    (tl_bswap64(s[2n]) << 64n) |\n"
             "    tl_bswap64(s[3n]);\n"
             "}\n");
}

static int emit_prelude(Writer *w, const LowerContract *c) {
  int ok = put(w, "// Generated by langc build --esm (trustee-lang S5)\n");
  ok = ok && put(w, "export const initStorage = [");
  for (size_t i = 0; i < c->pair_count && ok; i++) {
    ok = put(w, i == 0 ? "\n  [" : ",\n  [") &&
         put_word(w, c->pairs[i].slot) &&
         put(w, ", ") &&
         put_word(w, c->pairs[i].val) &&
         put(w, "]");
  }
  ok = ok && put(w, c->pair_count > 0 ? "\n];\n" : "];\n");
  ok = ok && put(w, "export const __views = [");
  size_t vc = 0;
  for (size_t i = 0; i < c->prog.func_count && ok; i++) {
    if (c->is_view != NULL && c->is_view[i]) {
      ok = (vc == 0 || put(w, ", ")) && put_js_string(w, c->prog.funcs[i].name);
      vc++;
    }
  }
  ok = ok && put(w, "];\n");
  if (ok && (w->uses & USE_U256) != 0u) {
    ok = put(w,
             "\nfunction tl_u256(x) {\n"
             "  return typeof x === \"bigint\" ? BigInt.asUintN(256, x) : 0n;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_ADD)) != 0u) {
    ok = put(w,
             "\nfunction tl_add(a, b) {\n"
             "  return BigInt.asUintN(64, a + b);\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_MUL)) != 0u) {
    ok = put(w,
             "\nfunction tl_mul(a, b) {\n"
             "  return BigInt.asUintN(64, a * b);\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_SUB)) != 0u) {
    ok = put(w,
             "\nfunction tl_sub(a, b) {\n"
             "  return a < b ? 0n : a - b;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_DIV)) != 0u) {
    ok = put(w,
             "\nfunction tl_div(a, d) {\n"
             "  return d === 0n ? 0n : a / d;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_MOD)) != 0u) {
    ok = put(w,
             "\nfunction tl_mod(a, d) {\n"
             "  return d === 0n ? 0n : a % d;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_ADD_CARRY)) != 0u) {
    ok = put(w,
             "\nfunction tl_add_carry(a, b) {\n"
             "  return BigInt.asUintN(256, a + b) > 0xffffffffffffffffn ? 1n : 0n;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_MUL_CARRY)) != 0u) {
    ok = put(w,
             "\nfunction tl_mul_carry(a, b) {\n"
             "  return BigInt.asUintN(256, a * b) > 0xffffffffffffffffn ? 1n : 0n;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_MIN)) != 0u) {
    ok = put(w,
             "\nfunction tl_min(a, b) {\n"
             "  return a < b ? a : b;\n"
             "}\n");
  }
  if (ok && (w->uses & USE_DIRTY) != 0u) {
    ok = put(w,
             "\nfunction tl_dirty(x, max) {\n"
             "  return x > max;\n"
             "}\n");
  }
  if (ok && (w->uses & (1u << (unsigned)IR_OP_KECCAK)) != 0u) {
    ok = emit_keccak_helper(w);
  }
  ok = ok && put(w,
                 "\nexport function __init(host) {\n"
                 "  for (const [slot, val] of initStorage) {\n"
                 "    host.sstore(slot, val);\n"
                 "  }\n"
                 "  return [0n, 0n];\n"
                 "}\n");
  return ok;
}

/* ---- expressions and statements ---- */

static int emit_expr(Writer *w, const IrExpr *e);

static int emit_call2(Writer *w, const char *fn, const IrExpr *a, const IrExpr *b) {
  return put(w, fn) && put(w, "(") && emit_expr(w, a) && put(w, ", ") && emit_expr(w, b) && put(w, ")");
}

static int emit_binary(Writer *w, const IrExpr *e) {
  switch (e->op) {
    case IR_OP_ADD: return emit_call2(w, "tl_add", e->left, e->right);
    case IR_OP_SUB: return emit_call2(w, "tl_sub", e->left, e->right);
    case IR_OP_MUL: return emit_call2(w, "tl_mul", e->left, e->right);
    case IR_OP_WORD_ADD:
      return put(w, "tl_u256((") && emit_expr(w, e->left) && put(w, ") + (") && emit_expr(w, e->right) && put(w, "))");
    case IR_OP_WORD_MUL:
      return put(w, "tl_u256((") && emit_expr(w, e->left) && put(w, ") * (") && emit_expr(w, e->right) && put(w, "))");
    case IR_OP_DIV: return emit_call2(w, "tl_div", e->left, e->right);
    case IR_OP_MOD: return emit_call2(w, "tl_mod", e->left, e->right);
    case IR_OP_EQ:
      return put(w, "((") && emit_expr(w, e->left) && put(w, ") === (") && emit_expr(w, e->right) && put(w, ") ? 1n : 0n)");
    case IR_OP_LE:
      return put(w, "((") && emit_expr(w, e->left) && put(w, ") <= (") && emit_expr(w, e->right) && put(w, ") ? 1n : 0n)");
    case IR_OP_LT:
      return put(w, "((") && emit_expr(w, e->left) && put(w, ") < (") && emit_expr(w, e->right) && put(w, ") ? 1n : 0n)");
    case IR_OP_OR:
      return put(w, "((") && emit_expr(w, e->left) && put(w, ") | (") && emit_expr(w, e->right) && put(w, "))");
    case IR_OP_MIN: return emit_call2(w, "tl_min", e->left, e->right);
    case IR_OP_ADD_CARRY: return emit_call2(w, "tl_add_carry", e->left, e->right);
    case IR_OP_MUL_CARRY: return emit_call2(w, "tl_mul_carry", e->left, e->right);
    case IR_OP_KECCAK: return emit_call2(w, "tl_keccak2", e->left, e->right);
  }
  return 0;
}

static int emit_expr(Writer *w, const IrExpr *e) {
  switch (e->kind) {
    case IR_EXPR_CONST:
      return fprintf(w->out, "%" PRIu64 "n", e->value) > 0;
    case IR_EXPR_LOCAL:
      return fprintf(w->out, "v%" PRIu32, e->local) > 0;
    case IR_EXPR_WORD:
      return put_word(w, e->word);
    case IR_EXPR_ENV:
      return put(w, e->field == IR_ENV_NOW ? "tl_u256(host.now())" : "tl_u256(host.caller())");
    case IR_EXPR_SLOAD:
      return put(w, "tl_u256(host.sload(") && emit_expr(w, e->left) && put(w, "))");
    case IR_EXPR_BINARY:
      return emit_binary(w, e);
    case IR_EXPR_LOAD:
      return 0; /* refused by scan_expr */
  }
  return 0;
}

static int emit_block(Writer *w, IrBlock b, unsigned level);

static int emit_stmt(Writer *w, const IrStmt *st, unsigned level) {
  switch (st->kind) {
    case IR_STMT_SET:
      return indent(w, level) && fprintf(w->out, "v%" PRIu32 " = ", st->local) > 0 &&
             emit_expr(w, st->expr) && put(w, ";\n");
    case IR_STMT_IF: {
      int ok = indent(w, level) && put(w, "if ((") && emit_expr(w, st->expr) && put(w, ") !== 0n) {\n") &&
               emit_block(w, st->body, level + 1u);
      if (ok && st->otherwise.count > 0) {
        ok = indent(w, level) && put(w, "} else {\n") && emit_block(w, st->otherwise, level + 1u);
      }
      return ok && indent(w, level) && put(w, "}\n");
    }
    case IR_STMT_REPEAT: { /* body sees counter values N down to 1 */
      int ok = indent(w, level) && fprintf(w->out, "v%" PRIu32 " = ", st->counter) > 0 &&
               emit_expr(w, st->expr) && put(w, ";\n") &&
               indent(w, level) && fprintf(w->out, "while (v%" PRIu32 " !== 0n) {\n", st->counter) > 0 &&
               emit_block(w, st->body, level + 1u) &&
               indent(w, level + 1u) &&
               fprintf(w->out, "v%" PRIu32 " = tl_sub(v%" PRIu32 ", 1n);\n", st->counter, st->counter) > 0 &&
               indent(w, level) && put(w, "}\n");
      return ok;
    }
    case IR_STMT_RETURN:
      return indent(w, level) && put(w, "return [0n, ") && emit_expr(w, st->expr) && put(w, "];\n");
    case IR_STMT_SSTORE:
      return indent(w, level) && put(w, "host.sstore(") && emit_expr(w, st->expr) && put(w, ", ") &&
             emit_expr(w, st->value) && put(w, ");\n");
    case IR_STMT_REFUSE:
      return indent(w, level) && fprintf(w->out, "return [%" PRIu32 "n, 0n];\n", st->code) > 0;
    case IR_STMT_STOP:
      return indent(w, level) && put(w, "return [0n, 0n];\n");
    case IR_STMT_LOG: {
      int ok = indent(w, level) && put(w, "host.log(") && put_js_string(w, st->name) && put(w, ", [");
      for (size_t i = 0; i < st->field_count && ok; i++) {
        ok = (i == 0 || put(w, ", ")) && put_js_string(w, scalar_abi_name(st->types[i]));
      }
      ok = ok && put(w, "], [");
      for (size_t i = 0; i < st->field_count && ok; i++) {
        ok = (i == 0 || put(w, ", ")) && emit_expr(w, st->fields[i]);
      }
      return ok && put(w, "]);\n");
    }
    case IR_STMT_CALL: {
      int is_transfer = strcmp(st->name, "transfer") == 0;
      int ok = indent(w, level) && put(w, is_transfer ? "if (!host.token_call(0n, " : "if (!host.token_call(1n, ") &&
               emit_expr(w, st->expr) && put(w, ", ") && emit_expr(w, st->fields[0]) && put(w, ", ") &&
               emit_expr(w, st->fields[1]) && put(w, ", ") &&
               (is_transfer ? put(w, "0n") : emit_expr(w, st->fields[2])) &&
               put(w, ")) {\n") &&
               indent(w, level + 1u) &&
               fprintf(w->out, "return [%" PRIu32 "n, 0n];\n", (uint32_t)IR_REFUSAL_TOKEN_CALL) > 0 &&
               indent(w, level) && put(w, "}\n");
      return ok;
    }
    case IR_STMT_ALLOC:
    case IR_STMT_WHILE:
      return 0; /* refused by scan_stmt */
  }
  return 0;
}

static int emit_block(Writer *w, IrBlock b, unsigned level) {
  for (size_t i = 0; i < b.count; i++) {
    if (!emit_stmt(w, b.items[i], level)) return 0;
  }
  return 1;
}

/* ---- entry and view exports ---- */

static int is_js_reserved(const char *s) {
  static const char *const RESERVED[] = {
      "BigInt",      "BigUint64Array", "Error",      "Function", "Infinity", "JSON",      "NaN",
      "Number",      "arguments",      "await",      "break",    "case",     "catch",     "class",
      "const",       "continue",       "debugger",   "default",  "delete",   "do",        "else",
      "enum",        "eval",           "export",     "extends",  "false",    "finally",   "for",
      "function",    "host",           "if",         "implements", "import", "in",        "instanceof",
      "interface",   "let",            "new",        "null",     "package",  "private",   "protected",
      "public",      "return",         "static",     "super",    "switch",   "this",      "throw",
      "true",        "try",            "typeof",     "undefined", "var",     "void",      "while",
      "with",        "yield",
  };
  for (size_t i = 0; i < sizeof RESERVED / sizeof RESERVED[0]; i++) {
    if (strcmp(s, RESERVED[i]) == 0) return 1;
  }
  return 0;
}

static int is_js_ident(const char *s) {
  if (s == NULL || s[0] == '\0') return 0;
  if ((s[0] == 't' && s[1] == 'l' && s[2] == '_') || (s[0] == 'T' && s[1] == 'L' && s[2] == '_')) return 0;
  if (!((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return 0;
  for (const char *p = s + 1; *p != '\0'; p++) {
    if (!((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return 0;
  }
  return !is_js_reserved(s);
}

static int emit_entry(Writer *w, const IrFunc *fn, size_t index) {
  int direct = is_js_ident(fn->name);
  int ok = direct ? fprintf(w->out, "\nexport function %s(host", fn->name) > 0
                  : fprintf(w->out, "\nfunction tl_e%" PRIu64 "(host", (uint64_t)index) > 0;
  for (uint32_t k = 0; k < (uint32_t)fn->param_count && ok; k++) {
    ok = fprintf(w->out, ", a%" PRIu32, k) > 0;
  }
  ok = ok && put(w, ") {\n");
  for (uint32_t k = 0; k < (uint32_t)fn->param_count && ok; k++) {
    ok = fprintf(w->out, "  let v%" PRIu32 " = tl_u256(a%" PRIu32 ");\n", k, k) > 0;
  }
  for (uint32_t k = (uint32_t)fn->param_count; k < fn->local_count && ok; k++) {
    ok = fprintf(w->out, "  let v%" PRIu32 " = 0n;\n", k) > 0;
  }
  for (uint32_t k = 0; k < (uint32_t)fn->param_count && ok; k++) {
    const char *bound = dirty_bound(fn->params[k]);
    if (bound != NULL) {
      ok = fprintf(w->out, "  if (tl_dirty(v%" PRIu32 ", %s)) {\n    return [%" PRIu32 "n, 0n];\n  }\n",
                   k, bound, (uint32_t)IR_REFUSAL_DIRTY_ARG) > 0;
    }
  }
  ok = ok && emit_block(w, fn->body, 1u) && put(w, "  return [0n, 0n];\n}\n");
  if (ok && !direct) {
    ok = fprintf(w->out, "export { tl_e%" PRIu64 " as ", (uint64_t)index) > 0 &&
         put_js_string(w, fn->name) && put(w, " };\n");
  }
  return ok;
}

int esm_build(const LowerContract *c, FILE *out, Diag *diag) {
  Writer w = {out, 0u};
  const char *why = scan_contract(&w, c);
  if (why != NULL) {
    return diag_fail(diag, "REFUSE_LOWER", NULL, "the esm target cannot hold %s", why) + 1;
  }
  int ok = emit_prelude(&w, c);
  for (size_t i = 0; i < c->prog.func_count && ok; i++) {
    ok = emit_entry(&w, &c->prog.funcs[i], i);
  }
  if (!ok || fflush(out) != 0 || ferror(out)) {
    return diag_fail(diag, "IO_WRITE", NULL, "cannot write the esm module") + 2;
  }
  return 0;
}
