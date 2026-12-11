/* The no-trap check of a Wasm 1.0 MVP module (S5 U3, ported from notary-lang
 * 1bcab14). Usage: notraptool FILE.wasm.
 * When the module is good, the tool exits 0 and prints nothing. At the first
 * failure, it prints one line `notraptool: FILE: REASON` on stderr and exits
 * 1. A usage error, or a file that the tool cannot read, gives exit 2.
 *
 * The tool reads the header (the magic and version 1), then each section by
 * its id and size in Wasm 1.0 order. Type and Global sections must hold only
 * i32 and i64 types with no multi-value results. Import section counts
 * imported functions and checks any imported memory limits. Memory section:
 * at most one memory, with a maximum equal to the minimum. Code section: each
 * body decodes its locals (i32 or i64) and each instruction against the list
 * of src/wasmop.h. A body must not have unreachable, call_indirect,
 * memory.grow, floats, an opcode outside the list, an i64.div_u or i64.rem_u
 * with no 5-op divisor guard, or a call with target >= N_imp + body_idx.
 * Data section: each segment must be an active segment of memory 0 with an
 * i32.const offset that fits inside the fixed memory bounds. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wasmop.h"

#define NOTRAP_ENUM(name, byte, imm) name = byte,
enum { WASM_OPS(NOTRAP_ENUM) };
#undef NOTRAP_ENUM

enum {
  MODULE_MAX = 4 << 20, /* the largest module: 4 MiB */
  GUARD_LEN = 5,        /* the instructions of the divisor guard */
  PAGE_BYTES = 65536,   /* Wasm linear memory page size */
  MAX_PAGES = 65536     /* Wasm 1.0 maximum linear memory pages */
};

/* One row of the list: the opcode byte and the kind of its immediate. */
typedef struct {
  unsigned byte;
  WasmImm imm;
} Op;

#define NOTRAP_ROW(name, byte, imm) {byte, imm},
static const Op ops[] = {WASM_OPS(NOTRAP_ROW)};
#undef NOTRAP_ROW

/* A decoded instruction: the opcode and the first number of its immediate
 * (0 when it has no immediate). */
typedef struct {
  unsigned op;
  uint64_t imm;
} Insn;

/* The module bytes from POS to END, cross-section state, and the reason of
 * the first failure. */
typedef struct {
  const unsigned char *bytes;
  size_t pos;
  size_t end;
  unsigned last_section;
  uint64_t func_imports;
  unsigned mem_count;
  uint64_t mem_pages;
  const char *why;
  char text[64];
} Reader;

static int fail(Reader *r, const char *why) {
  if (r->why == NULL) r->why = why;
  return 0;
}

static int get_byte(Reader *r, unsigned *v) {
  if (r->pos >= r->end) return fail(r, "truncated");
  *v = r->bytes[r->pos++];
  return 1;
}

/* An unsigned LEB128 of 32 bits. */
static int get_uleb32(Reader *r, uint64_t *v) {
  unsigned shift;
  unsigned b = 0x80u;
  uint64_t acc = 0;
  for (shift = 0; (b & 0x80u) != 0; shift += 7) {
    if (shift >= 32u) return fail(r, "LEB128 too long");
    if (!get_byte(r, &b)) return 0;
    if (shift == 28u && (b & 0xF0u) != 0)
      return fail(r, (b & 0x80u) != 0 ? "LEB128 too long" : "LEB128 out of range");
    acc |= (uint64_t)(b & 0x7Fu) << shift;
  }
  *v = acc;
  return 1;
}

/* A signed LEB128 of 32 bits, sign-extended into uint32_t. */
static int get_sleb32(Reader *r, uint32_t *v) {
  unsigned shift;
  unsigned b = 0x80u;
  uint32_t acc = 0;
  for (shift = 0; (b & 0x80u) != 0; shift += 7) {
    if (shift >= 32u) return fail(r, "LEB128 too long");
    if (!get_byte(r, &b)) return 0;
    if (shift == 28u) {
      unsigned sign = (b & 0x08u) != 0 ? 0x70u : 0x00u;
      if ((b & 0x80u) != 0) return fail(r, "LEB128 too long");
      if ((b & 0x70u) != sign) return fail(r, "LEB128 out of range");
      acc |= (uint32_t)(b & 0x0Fu) << 28;
    } else {
      acc |= (uint32_t)(b & 0x7Fu) << shift;
      if ((b & 0x80u) == 0 && (b & 0x40u) != 0) acc |= (~0u) << (shift + 7u);
    }
  }
  *v = acc;
  return 1;
}

/* A signed LEB128 of 64 bits, sign-extended into uint64_t. */
static int get_sleb64(Reader *r, uint64_t *v) {
  unsigned shift;
  unsigned b = 0x80u;
  uint64_t acc = 0;
  for (shift = 0; (b & 0x80u) != 0; shift += 7) {
    if (shift >= 64u) return fail(r, "LEB128 too long");
    if (!get_byte(r, &b)) return 0;
    if (shift == 63u) {
      unsigned sign = (b & 0x01u) != 0 ? 0x7Eu : 0x00u;
      if ((b & 0x80u) != 0) return fail(r, "LEB128 too long");
      if ((b & 0x7Eu) != sign) return fail(r, "LEB128 out of range");
      acc |= (uint64_t)(b & 0x01u) << 63;
    } else {
      acc |= (uint64_t)(b & 0x7Fu) << shift;
      if ((b & 0x80u) == 0 && (b & 0x40u) != 0) acc |= (~(uint64_t)0) << (shift + 7u);
    }
  }
  *v = acc;
  return 1;
}

static int skip_name(Reader *r) {
  uint64_t len = 0;
  if (!get_uleb32(r, &len)) return 0;
  if (len > r->end - r->pos) return fail(r, "truncated");
  r->pos += (size_t)len;
  return 1;
}

static int check_valtype(Reader *r, unsigned t) {
  if (t == WASM_TYPE_I32 || t == WASM_TYPE_I64) return 1;
  if (t == WASM_TYPE_F32 || t == WASM_TYPE_F64) return fail(r, "float type");
  snprintf(r->text, sizeof r->text, "value type 0x%02X outside the list", t);
  return fail(r, r->text);
}

static int is_float_op(unsigned op) {
  return op == 0x2Au || op == 0x2Bu || op == 0x38u || op == 0x39u || op == 0x43u || op == 0x44u ||
         (op >= 0x5Bu && op <= 0x66u) || (op >= 0x8Bu && op <= 0xA6u) ||
         (op >= 0xA8u && op <= 0xABu) || (op >= 0xAEu && op <= 0xBFu);
}

/* The row of the opcode BYTE in the list, or NULL. */
static const Op *find_op(unsigned byte) {
  size_t k;
  for (k = 0; k < sizeof ops / sizeof ops[0]; k++)
    if (ops[k].byte == byte) return &ops[k];
  return NULL;
}

/* Reads an immediate of the kind KIND. *FIRST gets its first number. */
static int immediate(Reader *r, WasmImm kind, uint64_t *first) {
  uint64_t n = 0;
  uint64_t k;
  uint64_t label = 0;
  uint32_t s32 = 0;
  unsigned bt = 0;
  int ok;
  switch (kind) {
    case WASM_IMM_NONE:
      return 1;
    case WASM_IMM_BLOCKTYPE:
      if (!get_byte(r, &bt)) return 0;
      if (bt == WASM_TYPE_VOID || bt == WASM_TYPE_I32 || bt == WASM_TYPE_I64) {
        *first = bt;
        return 1;
      }
      if (bt == WASM_TYPE_F32 || bt == WASM_TYPE_F64) return fail(r, "float type");
      return fail(r, "bad block type");
    case WASM_IMM_LABEL:
    case WASM_IMM_INDEX:
      return get_uleb32(r, first);
    case WASM_IMM_LABELS: /* N, then N labels and the default label */
      ok = get_uleb32(r, &n);
      for (k = 0; k <= n && ok; k++) ok = get_uleb32(r, &label);
      return ok;
    case WASM_IMM_MEMARG:
      return get_uleb32(r, first) && get_uleb32(r, &label);
    case WASM_IMM_I32:
      if (!get_sleb32(r, &s32)) return 0;
      *first = s32;
      return 1;
    case WASM_IMM_I64:
      return get_sleb64(r, first);
  }
  return fail(r, "an immediate kind outside the list");
}

/* The exact 5-op divisor guard: local.get Y, local.get Y, i64.eqz,
 * i64.extend_i32_u, i64.or leave Y | (Y == 0), which is never 0. LAST holds
 * the GUARD_LEN instructions before the division, the oldest first. */
static int guarded(const Insn *last) {
  return last[0].op == OP_LOCAL_GET && last[1].op == OP_LOCAL_GET && last[1].imm == last[0].imm &&
         last[2].op == OP_I64_EQZ && last[3].op == OP_I64_EXTEND_I32_U && last[4].op == OP_I64_OR;
}

/* A `call` with the target TARGET in function FUNC_IDX (N_imp + body_idx).
 * Every call target must come strictly before the caller, so the call graph
 * is acyclic. */
static int check_call(Reader *r, uint64_t func_idx, uint64_t target) {
  return target < func_idx || fail(r, "call target is not below caller");
}

/* Decodes one instruction of function FUNC_IDX, then adds it to LAST. */
static int check_insn(Reader *r, Insn *last, uint64_t func_idx) {
  Insn cur = {0, 0};
  const Op *row;
  int ok = get_byte(r, &cur.op);
  if (!ok) return 0;
  if (cur.op == 0x00u) return fail(r, "unreachable");
  if (cur.op == 0x11u) return fail(r, "call_indirect");
  if (cur.op == 0x40u) return fail(r, "memory.grow");
  if (is_float_op(cur.op)) return fail(r, "float opcode");
  row = find_op(cur.op);
  if (row == NULL) {
    snprintf(r->text, sizeof r->text, "opcode 0x%02X outside the list", cur.op);
    return fail(r, r->text);
  }
  if ((cur.op == OP_I64_DIV_U || cur.op == OP_I64_REM_U) && !guarded(last))
    return fail(r, "div_u or rem_u with no guard");
  ok = immediate(r, row->imm, &cur.imm);
  if (ok && cur.op == OP_CALL) ok = check_call(r, func_idx, cur.imm);
  memmove(last, last + 1, (GUARD_LEN - 1) * sizeof *last);
  last[GUARD_LEN - 1] = cur;
  return ok;
}

/* One function body at function index FUNC_IDX: its size, the locals (a
 * count, then each group: a count and a type), then the instructions. */
static int check_body(Reader *r, uint64_t func_idx) {
  Insn last[GUARD_LEN] = {{0, 0}};
  size_t outer = r->end;
  uint64_t size = 0;
  uint64_t n = 0;
  uint64_t i;
  uint64_t count = 0;
  unsigned type = 0;
  int ok = get_uleb32(r, &size) && (size <= r->end - r->pos || fail(r, "truncated"));
  if (!ok) return 0;
  r->end = r->pos + (size_t)size;
  ok = get_uleb32(r, &n);
  for (i = 0; i < n && ok; i++)
    ok = get_uleb32(r, &count) && get_byte(r, &type) && check_valtype(r, type);
  while (ok && r->pos < r->end) ok = check_insn(r, last, func_idx);
  r->end = outer;
  return ok;
}

static int check_code(Reader *r) {
  uint64_t n = 0;
  uint64_t i;
  int ok = get_uleb32(r, &n);
  for (i = 0; i < n && ok; i++) ok = check_body(r, r->func_imports + i);
  return ok;
}

/* One memory: the flags (1: a minimum and a maximum), then the limits. */
static int check_limits(Reader *r) {
  unsigned flags = 0;
  uint64_t min = 0;
  uint64_t max = 0;
  int ok = get_byte(r, &flags) && get_uleb32(r, &min);
  if (!ok) return 0;
  if (flags == WASM_LIMIT_MIN) return fail(r, "memory with no max");
  if (flags != WASM_LIMIT_MIN_MAX) {
    snprintf(r->text, sizeof r->text, "memory flags 0x%02X", flags);
    return fail(r, r->text);
  }
  if (!get_uleb32(r, &max)) return 0;
  if (max != min) return fail(r, "memory max is not equal to min");
  if (min > MAX_PAGES) return fail(r, "memory pages exceed 65536");
  if (r->mem_count > 0) return fail(r, "more than one memory");
  r->mem_count = 1;
  r->mem_pages = min;
  return 1;
}

static int check_memory(Reader *r) {
  uint64_t n = 0;
  uint64_t i;
  int ok = get_uleb32(r, &n);
  for (i = 0; i < n && ok; i++) ok = check_limits(r);
  return ok;
}

static int check_type(Reader *r) {
  uint64_t n = 0;
  uint64_t i;
  int ok = get_uleb32(r, &n);
  for (i = 0; i < n && ok; i++) {
    unsigned tag = 0;
    uint64_t p = 0;
    uint64_t q = 0;
    uint64_t j;
    unsigned t = 0;
    ok = get_byte(r, &tag) && (tag == WASM_TYPE_FUNC || fail(r, "bad function type tag")) &&
         get_uleb32(r, &p);
    for (j = 0; j < p && ok; j++) ok = get_byte(r, &t) && check_valtype(r, t);
    ok = ok && get_uleb32(r, &q) && (q <= 1 || fail(r, "multi-value result"));
    for (j = 0; j < q && ok; j++) ok = get_byte(r, &t) && check_valtype(r, t);
  }
  return ok;
}

static int skip_table_import(Reader *r) {
  unsigned elem = 0;
  unsigned flags = 0;
  uint64_t v = 0;
  int ok = get_byte(r, &elem) && (elem == 0x70u || fail(r, "bad table element type")) &&
           get_byte(r, &flags) && get_uleb32(r, &v);
  if (!ok) return 0;
  if (flags == WASM_LIMIT_MIN) return 1;
  if (flags == WASM_LIMIT_MIN_MAX) return get_uleb32(r, &v);
  return fail(r, "bad table limits");
}

static int check_import(Reader *r) {
  uint64_t n = 0;
  uint64_t i;
  int ok = get_uleb32(r, &n);
  for (i = 0; i < n && ok; i++) {
    unsigned kind = 0;
    uint64_t idx = 0;
    unsigned t = 0;
    unsigned mut = 0;
    ok = skip_name(r) && skip_name(r) && get_byte(r, &kind);
    if (!ok) break;
    if (kind == WASM_KIND_FUNC) {
      ok = get_uleb32(r, &idx);
      if (ok) r->func_imports++;
    } else if (kind == WASM_KIND_TABLE) {
      ok = skip_table_import(r);
    } else if (kind == WASM_KIND_MEMORY) {
      ok = check_limits(r);
    } else if (kind == WASM_KIND_GLOBAL) {
      ok = get_byte(r, &t) && check_valtype(r, t) && get_byte(r, &mut) &&
           (mut <= 1u || fail(r, "bad global mutability"));
    } else {
      ok = fail(r, "bad import kind");
    }
  }
  return ok;
}

static int check_global(Reader *r) {
  uint64_t n = 0;
  uint64_t i;
  int ok = get_uleb32(r, &n);
  for (i = 0; i < n && ok; i++) {
    unsigned t = 0;
    unsigned mut = 0;
    unsigned op = 0;
    unsigned end_op = 0;
    uint32_t s32 = 0;
    uint64_t u64 = 0;
    ok = get_byte(r, &t) && check_valtype(r, t) && get_byte(r, &mut) &&
         (mut <= 1u || fail(r, "bad global mutability")) && get_byte(r, &op);
    if (!ok) break;
    if (op == OP_I32_CONST) ok = get_sleb32(r, &s32);
    else if (op == OP_I64_CONST) ok = get_sleb64(r, &u64);
    else if (op == OP_GLOBAL_GET) ok = get_uleb32(r, &u64);
    else if (is_float_op(op)) ok = fail(r, "float opcode");
    else ok = fail(r, "bad global init expr");
    ok = ok && get_byte(r, &end_op) && (end_op == OP_END || fail(r, "bad global init expr"));
  }
  return ok;
}

static int check_data(Reader *r) {
  uint64_t n = 0;
  uint64_t i;
  uint64_t mem_bytes = r->mem_pages * (uint64_t)PAGE_BYTES;
  int ok = get_uleb32(r, &n);
  if (ok && n > 0 && r->mem_count == 0) return fail(r, "data segment with no memory");
  for (i = 0; i < n && ok; i++) {
    uint64_t memidx = 0;
    unsigned op = 0;
    unsigned end_op = 0;
    uint32_t off32 = 0;
    uint64_t len = 0;
    uint64_t offset;
    ok = get_uleb32(r, &memidx) &&
         (memidx == 0 || fail(r, "data segment is not active memory 0")) &&
         get_byte(r, &op) && (op == OP_I32_CONST || fail(r, "data offset is not i32.const")) &&
         get_sleb32(r, &off32) && get_byte(r, &end_op) &&
         (end_op == OP_END || fail(r, "data offset has no end")) && get_uleb32(r, &len) &&
         (len <= r->end - r->pos || fail(r, "truncated"));
    if (!ok) break;
    offset = (uint64_t)off32;
    if (offset > mem_bytes || len > mem_bytes - offset)
      return fail(r, "data segment out of memory bounds");
    r->pos += (size_t)len;
  }
  return ok;
}

/* One section: its id, its size, then its contents. Known sections must
 * appear in strictly increasing Wasm 1.0 id order. */
static int check_section(Reader *r) {
  size_t outer = r->end;
  unsigned id = 0;
  uint64_t size = 0;
  int ok = get_byte(r, &id) && get_uleb32(r, &size) &&
           (size <= r->end - r->pos || fail(r, "truncated"));
  if (!ok) return 0;
  if (id > WASM_SEC_DATA) {
    snprintf(r->text, sizeof r->text, "unknown section id %u", id);
    return fail(r, r->text);
  }
  if (id != WASM_SEC_CUSTOM) {
    if (id <= r->last_section) return fail(r, "section order is not valid");
    r->last_section = id;
  }
  r->end = r->pos + (size_t)size;
  switch ((WasmSection)id) {
    case WASM_SEC_TYPE:
      ok = check_type(r);
      break;
    case WASM_SEC_IMPORT:
      ok = check_import(r);
      break;
    case WASM_SEC_MEMORY:
      ok = check_memory(r);
      break;
    case WASM_SEC_GLOBAL:
      ok = check_global(r);
      break;
    case WASM_SEC_CODE:
      ok = check_code(r);
      break;
    case WASM_SEC_DATA:
      ok = check_data(r);
      break;
    case WASM_SEC_CUSTOM:
    case WASM_SEC_FUNCTION:
    case WASM_SEC_TABLE:
    case WASM_SEC_EXPORT:
    case WASM_SEC_START:
    case WASM_SEC_ELEMENT:
      r->pos = r->end;
      break;
  }
  ok = ok && (r->pos == r->end || fail(r, "a section size does not match its contents"));
  r->end = outer;
  return ok;
}

static int check_module(Reader *r) {
  static const unsigned char header[8] = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};
  int ok = (r->end >= sizeof header || fail(r, "truncated")) &&
           (memcmp(r->bytes, header, sizeof header) == 0 ||
            fail(r, "no wasm magic and version 1"));
  r->pos = ok ? sizeof header : 0;
  while (ok && r->pos < r->end) ok = check_section(r);
  return ok;
}

int main(int argc, char **argv) {
  unsigned char *buf;
  Reader r;
  FILE *f;
  int bad;
  int ok;
  if (argc != 2) {
    fputs("usage: notraptool FILE.wasm\n", stderr);
    return 2;
  }
  buf = malloc(MODULE_MAX + 1);
  if (buf == NULL) {
    fputs("notraptool: out of memory\n", stderr);
    return 2;
  }
  memset(&r, 0, sizeof r);
  r.bytes = buf;
  f = fopen(argv[1], "rb");
  if (f == NULL) {
    fprintf(stderr, "notraptool: %s: cannot open the file\n", argv[1]);
    free(buf);
    return 2;
  }
  r.end = fread(buf, 1, MODULE_MAX + 1, f);
  bad = ferror(f);
  fclose(f);
  if (bad) {
    fprintf(stderr, "notraptool: %s: cannot read the file\n", argv[1]);
    free(buf);
    return 2;
  }
  ok = r.end <= MODULE_MAX ? check_module(&r) : fail(&r, "the module is larger than 4 MiB");
  if (ok) {
    free(buf);
    return 0;
  }
  fprintf(stderr, "notraptool: %s: %s\n", argv[1], r.why == NULL ? "no reason" : r.why);
  free(buf);
  return 1;
}
