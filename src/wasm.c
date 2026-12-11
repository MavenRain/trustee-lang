/* The Wasm 1.0 back end (S5 U4). See src/wasm.h and W/s5/S5-DESIGN.md sec B.
   A word is 32 bytes of linear memory, little-endian (4 i64 limbs). Every
   pointer is a compile-time constant, so no access is out of bounds. The
   writer is a two-pass stream: a Sink with no file counts the bytes of a
   part, then the part is written after its size. */
#include "wasm.h"
#include <stdint.h>
#include <string.h>
#include "wasmop.h"

#define X(name, byte, imm) W_##name = (byte),
enum { WASM_OPS(X) W_OPS_LAST };
#undef X

enum { /* the memory map: fixed regions, then names, frame and slots */
  IO_ARGS = 0, IO_RET = 1024, TOKEN_AT = 1056, ARG_AT = 1088, LOG_AT = 1184,
  KST_AT = 2208, KBLK_AT = 2408, MUL_AT = 2472, DIVQ_AT = 2504, DIVR_AT = 2536,
  RC_AT = 2568, NAMES_AT = 2760,
  PARAMS_MAX = 32, LOG_MAX = 32, LOGS_MAX = 4096, LOCALS_MAX = 65536,
  EXPR_SLOTS = 256, PAGES_MAX = 64
};

enum { /* function indices: imports, helpers (each calls only lower ones), __init */
  F_NOW, F_CALLER, F_SLOAD, F_SSTORE, F_LOG, F_TOKEN,
  F_COPY, F_ZERO, F_SET, F_EQ, F_LT, F_LE, F_MIN, F_NZ, F_ADD, F_SUB, F_ADDC,
  F_MUL, F_MULC, F_DIVMOD, F_KECCAK, F_INIT,
  IMPORTS = F_COPY, HELPERS = F_INIT - F_COPY
};

enum { T_P1, T_P2, T_P5, T_P5R, T_R, T_P1L, T_P2R, T_P1R, T_P3, T_P4, TYPES };

typedef struct {
  const char *params; /* 'i' is i32, 'l' is i64 */
  int result;         /* 1: one i32 result */
} FnType;

static const FnType fn_types[TYPES] = {
  {"i", 0}, {"ii", 0}, {"iiiii", 0}, {"iiiii", 1}, {"", 1},
  {"il", 0}, {"ii", 1}, {"i", 1}, {"iii", 0}, {"iiii", 0}};

static const unsigned char func_type[F_INIT + 1] = {
  T_P1, T_P1, T_P2, T_P2, T_P5, T_P5R,
  T_P2, T_P1, T_P1L, T_P2R, T_P2R, T_P2R, T_P3, T_P1R, T_P3, T_P3, T_P3,
  T_P3, T_P3, T_P4, T_P3, T_R};

static const char *const import_names[IMPORTS] = {
  "now", "caller", "sload", "sstore", "log", "token_call"};

static const uint64_t round_constants[24] = {
  0x0000000000000001u, 0x0000000000008082u, 0x800000000000808Au, 0x8000000080008000u,
  0x000000000000808Bu, 0x0000000080000001u, 0x8000000080008081u, 0x8000000000008009u,
  0x000000000000008Au, 0x0000000000000088u, 0x0000000080008009u, 0x000000008000000Au,
  0x000000008000808Bu, 0x800000000000008Bu, 0x8000000000008089u, 0x8000000000008003u,
  0x8000000000008002u, 0x8000000000000080u, 0x000000000000800Au, 0x800000008000000Au,
  0x8000000080008081u, 0x8000000000008080u, 0x0000000080000001u, 0x8000000080008008u};

static const unsigned char rho[5][5] = { /* rho[x][y] */
  {0, 36, 3, 41, 18}, {1, 44, 10, 45, 2}, {62, 6, 43, 15, 61},
  {28, 55, 25, 21, 56}, {27, 20, 39, 8, 14}};

typedef struct {
  const IrStmt *at;
  uint32_t name, types; /* memory offsets of the name and the type bytes */
} LogSite;

typedef struct {
  const LowerContract *c;
  LogSite logs[LOGS_MAX];
  size_t log_count;
  uint32_t names_len, frame, expr, pages;
} Ctx;

typedef struct {
  FILE *out; /* NULL: count only */
  size_t n;
} Sink;

/* ---- the byte stream ---- */

static void put(Sink *s, unsigned b) {
  if (s->out != NULL) fputc((int)(b & 0xFFu), s->out);
  s->n++;
}

static void uleb(Sink *s, uint64_t v) {
  do {
    unsigned b = (unsigned)(v & 0x7Fu);
    v >>= 7;
    put(s, v != 0 ? (b | 0x80u) : b);
  } while (v != 0);
}

/* The signed LEB128 of the two's complement value V. */
static void sleb(Sink *s, uint64_t v) {
  int more = 1;
  while (more) {
    unsigned b = (unsigned)(v & 0x7Fu);
    int negative = (v >> 63) != 0;
    v = negative ? ((v >> 7) | (UINT64_C(0x7F) << 57)) : (v >> 7);
    more = !((v == 0 && (b & 0x40u) == 0) || (v == UINT64_MAX && (b & 0x40u) != 0));
    put(s, more ? (b | 0x80u) : b);
  }
}

static void name(Sink *s, const char *text) {
  size_t n = strlen(text);
  uleb(s, n);
  for (size_t i = 0; i < n; i++) put(s, (unsigned char)text[i]);
}

typedef void (*Part)(Sink *, const Ctx *, size_t);

static void sized(Sink *s, const Ctx *x, Part part, size_t k) {
  Sink count = {NULL, 0};
  part(&count, x, k);
  uleb(s, count.n);
  part(s, x, k);
}

/* ---- ops ---- */

static void lg(Sink *s, unsigned i) { put(s, W_OP_LOCAL_GET); uleb(s, i); }
static void ls(Sink *s, unsigned i) { put(s, W_OP_LOCAL_SET); uleb(s, i); }
static void ic(Sink *s, uint32_t v) { put(s, W_OP_I32_CONST); sleb(s, v); }
static void lc(Sink *s, uint64_t v) { put(s, W_OP_I64_CONST); sleb(s, v); }
static void call(Sink *s, unsigned f) { put(s, W_OP_CALL); uleb(s, f); }
static void mem(Sink *s, unsigned op, unsigned align, uint32_t off) {
  put(s, op);
  uleb(s, align);
  uleb(s, off);
}
static void ld64(Sink *s, uint32_t off) { mem(s, W_OP_I64_LOAD, 3, off); }
static void st64(Sink *s, uint32_t off) { mem(s, W_OP_I64_STORE, 3, off); }
static void ld32(Sink *s, uint32_t off) { mem(s, W_OP_I32_LOAD, 2, off); }
static void st32(Sink *s, uint32_t off) { mem(s, W_OP_I32_STORE, 2, off); }
static void ld8(Sink *s, uint32_t off) { mem(s, W_OP_I32_LOAD8_U, 0, off); }
static void st8(Sink *s, uint32_t off) { mem(s, W_OP_I32_STORE8, 0, off); }
static void open_block(Sink *s, unsigned op) { put(s, op); put(s, 0x40); }
static void inc(Sink *s, unsigned i) { lg(s, i); ic(s, 1); put(s, W_OP_I32_ADD); ls(s, i); }
/* br_if 1 when local I >= N: the head of a counted loop. */
static void exit_ge(Sink *s, unsigned i, uint32_t n) {
  lg(s, i);
  ic(s, n);
  put(s, W_OP_I32_GE_U);
  put(s, W_OP_BR_IF);
  uleb(s, 1);
}
static void loop_back(Sink *s) {
  put(s, W_OP_BR);
  uleb(s, 0);
  put(s, W_OP_END);
  put(s, W_OP_END);
}

/* The local groups of a body: N (count, type) pairs. */
static void locals(Sink *s, size_t n, const unsigned (*groups)[2]) {
  uleb(s, n);
  for (size_t i = 0; i < n; i++) {
    uleb(s, groups[i][0]);
    put(s, groups[i][1] != 0 ? 0x7E : 0x7F);
  }
}

/* ---- helpers (function indices F_COPY to F_KECCAK) ---- */

static void h_copy(Sink *s) {
  for (unsigned k = 0; k < 4; k++) { lg(s, 0); lg(s, 1); ld64(s, 8 * k); st64(s, 8 * k); }
}

static void h_zero(Sink *s) {
  for (unsigned k = 0; k < 4; k++) { lg(s, 0); lc(s, 0); st64(s, 8 * k); }
}

static void h_set(Sink *s) {
  lg(s, 0); lg(s, 1); st64(s, 0);
  for (unsigned k = 1; k < 4; k++) { lg(s, 0); lc(s, 0); st64(s, 8 * k); }
}

static void limb_pair(Sink *s, unsigned k, unsigned op) {
  lg(s, 0); ld64(s, 8 * k); lg(s, 1); ld64(s, 8 * k); put(s, op);
}

static void h_eq(Sink *s) {
  limb_pair(s, 0, W_OP_I64_EQ);
  for (unsigned k = 1; k < 4; k++) { limb_pair(s, k, W_OP_I64_EQ); put(s, W_OP_I32_AND); }
}

static void h_lt(Sink *s) {
  limb_pair(s, 0, W_OP_I64_LT_U);
  for (unsigned k = 1; k < 4; k++) {
    limb_pair(s, k, W_OP_I64_EQ);
    put(s, W_OP_I32_AND);
    limb_pair(s, k, W_OP_I64_LT_U);
    put(s, W_OP_I32_OR);
  }
}

static void h_le(Sink *s) { lg(s, 1); lg(s, 0); call(s, F_LT); put(s, W_OP_I32_EQZ); }

static void h_min(Sink *s) {
  lg(s, 0); lg(s, 2); lg(s, 1); lg(s, 2); lg(s, 1); call(s, F_LT);
  put(s, W_OP_SELECT);
  call(s, F_COPY);
}

static void high_nonzero(Sink *s, unsigned p) { /* (limb 1 | limb 2 | limb 3) != 0 */
  lg(s, p); ld64(s, 8); lg(s, p); ld64(s, 16); put(s, W_OP_I64_OR);
  lg(s, p); ld64(s, 24); put(s, W_OP_I64_OR);
  put(s, W_OP_I64_EQZ); put(s, W_OP_I32_EQZ);
}

static void h_nz(Sink *s) {
  lg(s, 0); ld64(s, 0); lg(s, 0); ld64(s, 8); put(s, W_OP_I64_OR);
  lg(s, 0); ld64(s, 16); put(s, W_OP_I64_OR); lg(s, 0); ld64(s, 24); put(s, W_OP_I64_OR);
  put(s, W_OP_I64_EQZ); put(s, W_OP_I32_EQZ);
}

static const unsigned carry_locals[2][2] = {{3, 1}, {1, 0}}; /* t 3, c 4, r 5; c1 6 */

/* One limb K of DST := A op B with the carry (or borrow) in local 4. */
static void carry_limb(Sink *s, unsigned k, unsigned op, unsigned lt_first) {
  lg(s, 1); ld64(s, 8 * k); lg(s, 4); put(s, op); ls(s, 3);
  if (lt_first) { lg(s, 3); lg(s, 1); ld64(s, 8 * k); } else { lg(s, 1); ld64(s, 8 * k); lg(s, 4); }
  put(s, W_OP_I64_LT_U); ls(s, 6);
  lg(s, 3); lg(s, 2); ld64(s, 8 * k); put(s, op); ls(s, 5);
  if (lt_first) { lg(s, 5); lg(s, 2); ld64(s, 8 * k); } else { lg(s, 3); lg(s, 2); ld64(s, 8 * k); }
  put(s, W_OP_I64_LT_U); lg(s, 6); put(s, W_OP_I32_OR); put(s, W_OP_I64_EXTEND_I32_U); ls(s, 4);
  lg(s, 0); lg(s, 5); st64(s, 8 * k);
}

static void h_add(Sink *s) {
  for (unsigned k = 0; k < 4; k++) carry_limb(s, k, W_OP_I64_ADD, 1);
}

static void h_sub(Sink *s) { /* saturates at 0 */
  lg(s, 1); lg(s, 2); call(s, F_LT);
  open_block(s, W_OP_IF); lg(s, 0); call(s, F_ZERO); put(s, W_OP_RETURN); put(s, W_OP_END);
  for (unsigned k = 0; k < 4; k++) carry_limb(s, k, W_OP_I64_SUB, 0);
}

static void carry_tail(Sink *s, unsigned f) { /* DST := 1 when A f B is above 2^64 - 1 */
  lg(s, 0); lg(s, 1); lg(s, 2); call(s, f);
  lg(s, 0); high_nonzero(s, 0); put(s, W_OP_I64_EXTEND_I32_U); call(s, F_SET);
}

static void h_mul(Sink *s) { /* i 3, j 4, ai 5, carry 6, t 7, p 8; 32-bit limbs */
  ic(s, MUL_AT); call(s, F_ZERO);
  open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
  exit_ge(s, 3, 8);
  lg(s, 1); lg(s, 3); ic(s, 2); put(s, W_OP_I32_SHL); put(s, W_OP_I32_ADD); ld32(s, 0);
  put(s, W_OP_I64_EXTEND_I32_U); ls(s, 5);
  lc(s, 0); ls(s, 6); ic(s, 0); ls(s, 4);
  open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
  lg(s, 3); lg(s, 4); put(s, W_OP_I32_ADD); ic(s, 8); put(s, W_OP_I32_GE_U); put(s, W_OP_BR_IF); uleb(s, 1);
  ic(s, MUL_AT); lg(s, 3); lg(s, 4); put(s, W_OP_I32_ADD); ic(s, 2); put(s, W_OP_I32_SHL);
  put(s, W_OP_I32_ADD); ls(s, 8);
  lg(s, 8); ld32(s, 0); put(s, W_OP_I64_EXTEND_I32_U);
  lg(s, 5); lg(s, 2); lg(s, 4); ic(s, 2); put(s, W_OP_I32_SHL); put(s, W_OP_I32_ADD); ld32(s, 0);
  put(s, W_OP_I64_EXTEND_I32_U); put(s, W_OP_I64_MUL); put(s, W_OP_I64_ADD);
  lg(s, 6); put(s, W_OP_I64_ADD); ls(s, 7);
  lg(s, 8); lg(s, 7); put(s, W_OP_I32_WRAP_I64); st32(s, 0);
  lg(s, 7); lc(s, 32); put(s, W_OP_I64_SHR_U); ls(s, 6);
  inc(s, 4);
  loop_back(s);
  inc(s, 3);
  loop_back(s);
  lg(s, 0); ic(s, MUL_AT); call(s, F_COPY);
}

/* q 0, r 1, a 2, b 3; rem 4..7, num 8..11, den 12..15, n 16, c 17, t 18,
   borrow 19, b1 20. Restoring division: 256 steps, no Wasm div or rem. */
static void h_divmod(Sink *s) {
  static const unsigned chain[8] = {7, 6, 5, 4, 11, 10, 9, 8};
  lg(s, 3); call(s, F_NZ); put(s, W_OP_I32_EQZ);
  open_block(s, W_OP_IF);
  lg(s, 0); call(s, F_ZERO); lg(s, 1); call(s, F_ZERO); put(s, W_OP_RETURN);
  put(s, W_OP_END);
  for (unsigned k = 0; k < 4; k++) {
    lg(s, 2); ld64(s, 8 * k); ls(s, 8 + k);
    lg(s, 3); ld64(s, 8 * k); ls(s, 12 + k);
  }
  ic(s, 256); ls(s, 16);
  open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
  lg(s, 16); put(s, W_OP_I32_EQZ); put(s, W_OP_BR_IF); uleb(s, 1);
  lg(s, 7); lc(s, 63); put(s, W_OP_I64_SHR_U); put(s, W_OP_I32_WRAP_I64); ls(s, 17);
  for (unsigned m = 0; m < 7; m++) {
    lg(s, chain[m]); lc(s, 1); put(s, W_OP_I64_SHL);
    lg(s, chain[m + 1]); lc(s, 63); put(s, W_OP_I64_SHR_U); put(s, W_OP_I64_OR); ls(s, chain[m]);
  }
  lg(s, 8); lc(s, 1); put(s, W_OP_I64_SHL); ls(s, 8);
  lg(s, 4); lg(s, 12); put(s, W_OP_I64_LT_U);
  for (unsigned k = 1; k < 4; k++) {
    lg(s, 4 + k); lg(s, 12 + k); put(s, W_OP_I64_EQ); put(s, W_OP_I32_AND);
    lg(s, 4 + k); lg(s, 12 + k); put(s, W_OP_I64_LT_U); put(s, W_OP_I32_OR);
  }
  put(s, W_OP_I32_EQZ); lg(s, 17); put(s, W_OP_I32_OR);
  open_block(s, W_OP_IF);
  lc(s, 0); ls(s, 19);
  for (unsigned k = 0; k < 4; k++) {
    lg(s, 4 + k); lg(s, 19); put(s, W_OP_I64_SUB); ls(s, 18);
    lg(s, 4 + k); lg(s, 19); put(s, W_OP_I64_LT_U); ls(s, 20);
    lg(s, 18); lg(s, 12 + k); put(s, W_OP_I64_SUB); ls(s, 4 + k);
    lg(s, 18); lg(s, 12 + k); put(s, W_OP_I64_LT_U); lg(s, 20); put(s, W_OP_I32_OR);
    put(s, W_OP_I64_EXTEND_I32_U); ls(s, 19);
  }
  lg(s, 8); lc(s, 1); put(s, W_OP_I64_OR); ls(s, 8);
  put(s, W_OP_END);
  lg(s, 16); ic(s, 1); put(s, W_OP_I32_SUB); ls(s, 16);
  loop_back(s);
  for (unsigned k = 0; k < 4; k++) { lg(s, 0); lg(s, 8 + k); st64(s, 8 * k); }
  for (unsigned k = 0; k < 4; k++) { lg(s, 1); lg(s, 4 + k); st64(s, 8 * k); }
}

/* dst 0, a 1, b 2; k 3, lanes 4..28, B 29..53, C 54..58, D 59, round 60.
   DST := keccak256(be(A) . be(B)), little-endian (EVM SHA3 of 64 bytes). */
static void h_keccak(Sink *s) {
  open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
  exit_ge(s, 3, 32);
  for (unsigned half = 0; half < 2; half++) {
    ic(s, KBLK_AT + 32 * half); lg(s, 3); put(s, W_OP_I32_ADD);
    lg(s, 1 + half); ic(s, 31); lg(s, 3); put(s, W_OP_I32_SUB); put(s, W_OP_I32_ADD); ld8(s, 0);
    st8(s, 0);
  }
  inc(s, 3);
  loop_back(s);
  for (unsigned i = 0; i < 8; i++) { ic(s, KBLK_AT); ld64(s, 8 * i); ls(s, 4 + i); }
  lc(s, 1); ls(s, 4 + 8);                          /* pad byte 64: 0x01 */
  lc(s, UINT64_C(0x8000000000000000)); ls(s, 4 + 16); /* pad byte 135: 0x80 */
  open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
  exit_ge(s, 60, 24);
  for (unsigned x = 0; x < 5; x++) {
    lg(s, 4 + x);
    for (unsigned y = 1; y < 5; y++) { lg(s, 4 + x + 5 * y); put(s, W_OP_I64_XOR); }
    ls(s, 54 + x);
  }
  for (unsigned x = 0; x < 5; x++) {
    lg(s, 54 + (x + 4) % 5); lg(s, 54 + (x + 1) % 5); lc(s, 1); put(s, W_OP_I64_ROTL);
    put(s, W_OP_I64_XOR); ls(s, 59);
    for (unsigned y = 0; y < 5; y++) {
      lg(s, 4 + x + 5 * y); lg(s, 59); put(s, W_OP_I64_XOR); ls(s, 4 + x + 5 * y);
    }
  }
  for (unsigned x = 0; x < 5; x++) {
    for (unsigned y = 0; y < 5; y++) {
      lg(s, 4 + x + 5 * y); lc(s, rho[x][y]); put(s, W_OP_I64_ROTL);
      ls(s, 29 + y + 5 * ((2 * x + 3 * y) % 5));
    }
  }
  for (unsigned y = 0; y < 5; y++) {
    for (unsigned x = 0; x < 5; x++) {
      lg(s, 29 + x + 5 * y); lg(s, 29 + (x + 1) % 5 + 5 * y); lc(s, UINT64_MAX);
      put(s, W_OP_I64_XOR); lg(s, 29 + (x + 2) % 5 + 5 * y); put(s, W_OP_I64_AND);
      put(s, W_OP_I64_XOR); ls(s, 4 + x + 5 * y);
    }
  }
  lg(s, 4); ic(s, RC_AT); lg(s, 60); ic(s, 3); put(s, W_OP_I32_SHL); put(s, W_OP_I32_ADD);
  ld64(s, 0); put(s, W_OP_I64_XOR); ls(s, 4);
  inc(s, 60);
  loop_back(s);
  for (unsigned i = 0; i < 4; i++) { ic(s, KST_AT); lg(s, 4 + i); st64(s, 8 * i); }
  ic(s, 0); ls(s, 3);
  open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
  exit_ge(s, 3, 32);
  lg(s, 0); lg(s, 3); put(s, W_OP_I32_ADD);
  ic(s, KST_AT + 31); lg(s, 3); put(s, W_OP_I32_SUB); ld8(s, 0); st8(s, 0);
  inc(s, 3);
  loop_back(s);
}

static void helper(Sink *s, size_t k) {
  static const unsigned none[1][2] = {{0, 0}};
  static const unsigned mul_l[3][2] = {{2, 0}, {3, 1}, {1, 0}};
  static const unsigned div_l[4][2] = {{12, 1}, {2, 0}, {2, 1}, {1, 0}};
  static const unsigned kec_l[3][2] = {{1, 0}, {56, 1}, {1, 0}};
  switch (k + F_COPY) {
    case F_COPY: locals(s, 0, none); h_copy(s); break;
    case F_ZERO: locals(s, 0, none); h_zero(s); break;
    case F_SET: locals(s, 0, none); h_set(s); break;
    case F_EQ: locals(s, 0, none); h_eq(s); break;
    case F_LT: locals(s, 0, none); h_lt(s); break;
    case F_LE: locals(s, 0, none); h_le(s); break;
    case F_MIN: locals(s, 0, none); h_min(s); break;
    case F_NZ: locals(s, 0, none); h_nz(s); break;
    case F_ADD: locals(s, 2, carry_locals); h_add(s); break;
    case F_SUB: locals(s, 2, carry_locals); h_sub(s); break;
    case F_ADDC: locals(s, 0, none); carry_tail(s, F_ADD); break;
    case F_MUL: locals(s, 3, mul_l); h_mul(s); break;
    case F_MULC: locals(s, 0, none); carry_tail(s, F_MUL); break;
    case F_DIVMOD: locals(s, 4, div_l); h_divmod(s); break;
    case F_KECCAK: locals(s, 3, kec_l); h_keccak(s); break;
    default: break;
  }
  put(s, W_OP_END);
}

/* ---- the contract code ---- */

static uint32_t slot(const Ctx *x, uint32_t d) { return x->expr + 32u * d; }
static uint32_t local_at(const Ctx *x, uint32_t i) { return x->frame + 32u * i; }

static uint64_t limb(const unsigned char *w, unsigned k) { /* W is big-endian */
  uint64_t v = 0;
  for (unsigned m = 0; m < 8; m++) v = (v << 8) | w[24 - 8 * k + m];
  return v;
}

static void store_word(Sink *s, uint32_t dst, const unsigned char *w) {
  for (unsigned k = 0; k < 4; k++) { ic(s, dst); lc(s, limb(w, k)); st64(s, 8 * k); }
}

static void call3(Sink *s, unsigned f, uint32_t p, uint32_t q, uint32_t r) {
  ic(s, p); ic(s, q); ic(s, r); call(s, f);
}

static void emit_op(Sink *s, IrOp op, uint32_t dst, uint32_t a, uint32_t b) {
  switch (op) {
    case IR_OP_ADD:
    case IR_OP_MUL: /* the low limb: the result modulo 2^64 */
      ic(s, dst); ic(s, a); ld64(s, 0); ic(s, b); ld64(s, 0);
      put(s, op == IR_OP_ADD ? W_OP_I64_ADD : W_OP_I64_MUL);
      call(s, F_SET);
      return;
    case IR_OP_EQ:
    case IR_OP_LE:
    case IR_OP_LT:
      ic(s, dst); ic(s, a); ic(s, b);
      call(s, op == IR_OP_EQ ? F_EQ : op == IR_OP_LE ? F_LE : F_LT);
      put(s, W_OP_I64_EXTEND_I32_U);
      call(s, F_SET);
      return;
    case IR_OP_OR:
      for (unsigned k = 0; k < 4; k++) {
        ic(s, dst); ic(s, a); ld64(s, 8 * k); ic(s, b); ld64(s, 8 * k);
        put(s, W_OP_I64_OR); st64(s, 8 * k);
      }
      return;
    case IR_OP_SUB: call3(s, F_SUB, dst, a, b); return;
    case IR_OP_ADD_CARRY: call3(s, F_ADDC, dst, a, b); return;
    case IR_OP_MUL_CARRY: call3(s, F_MULC, dst, a, b); return;
    case IR_OP_MIN: call3(s, F_MIN, dst, a, b); return;
    case IR_OP_KECCAK: call3(s, F_KECCAK, dst, a, b); return;
    case IR_OP_WORD_ADD: call3(s, F_ADD, dst, a, b); return;
    case IR_OP_WORD_MUL: call3(s, F_MUL, dst, a, b); return;
    case IR_OP_DIV: ic(s, dst); call3(s, F_DIVMOD, DIVR_AT, a, b); return;
    case IR_OP_MOD: ic(s, DIVQ_AT); call3(s, F_DIVMOD, dst, a, b); return;
  }
}

/* Writes the value of E at DST; the slots from D up are free. */
static void emit_expr(Sink *s, const Ctx *x, const IrExpr *e, uint32_t dst, uint32_t d) {
  switch (e->kind) {
    case IR_EXPR_CONST: ic(s, dst); lc(s, e->value); call(s, F_SET); return;
    case IR_EXPR_LOCAL: ic(s, dst); ic(s, local_at(x, e->local)); call(s, F_COPY); return;
    case IR_EXPR_WORD: store_word(s, dst, e->word); return;
    case IR_EXPR_ENV: ic(s, dst); call(s, e->field == IR_ENV_NOW ? F_NOW : F_CALLER); return;
    case IR_EXPR_SLOAD:
      emit_expr(s, x, e->left, slot(x, d), d + 1);
      ic(s, slot(x, d)); ic(s, dst); call(s, F_SLOAD);
      return;
    case IR_EXPR_BINARY:
      emit_expr(s, x, e->left, slot(x, d), d + 1);
      emit_expr(s, x, e->right, slot(x, d + 1), d + 2);
      emit_op(s, e->op, dst, slot(x, d), slot(x, d + 1));
      return;
    case IR_EXPR_LOAD: return; /* refused by scan_expr */
  }
}

static const LogSite *log_site(const Ctx *x, const IrStmt *st) {
  for (size_t i = 0; i < x->log_count; i++) {
    if (x->logs[i].at == st) return &x->logs[i];
  }
  return &x->logs[0];
}

static void emit_block(Sink *s, const Ctx *x, IrBlock b);

static void emit_stmt(Sink *s, const Ctx *x, const IrStmt *st) {
  switch (st->kind) {
    case IR_STMT_SET: emit_expr(s, x, st->expr, local_at(x, st->local), 0); return;
    case IR_STMT_IF:
      emit_expr(s, x, st->expr, slot(x, 0), 1);
      ic(s, slot(x, 0)); call(s, F_NZ);
      open_block(s, W_OP_IF);
      emit_block(s, x, st->body);
      if (st->otherwise.count > 0) { put(s, W_OP_ELSE); emit_block(s, x, st->otherwise); }
      put(s, W_OP_END);
      return;
    case IR_STMT_REPEAT: { /* the body sees the counter values N down to 1 */
      uint32_t at = local_at(x, st->counter);
      emit_expr(s, x, st->expr, at, 0);
      open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
      ic(s, at); call(s, F_NZ); put(s, W_OP_I32_EQZ); put(s, W_OP_BR_IF); uleb(s, 1);
      emit_block(s, x, st->body);
      ic(s, slot(x, 0)); lc(s, 1); call(s, F_SET);
      call3(s, F_SUB, at, at, slot(x, 0));
      loop_back(s);
      return;
    }
    case IR_STMT_RETURN:
      emit_expr(s, x, st->expr, IO_RET, 0);
      ic(s, 0); put(s, W_OP_RETURN);
      return;
    case IR_STMT_SSTORE:
      emit_expr(s, x, st->value, slot(x, 0), 1);
      emit_expr(s, x, st->expr, slot(x, 1), 2);
      ic(s, slot(x, 1)); ic(s, slot(x, 0)); call(s, F_SSTORE);
      return;
    case IR_STMT_REFUSE: ic(s, st->code); put(s, W_OP_RETURN); return;
    case IR_STMT_STOP: ic(s, 0); put(s, W_OP_RETURN); return;
    case IR_STMT_LOG: {
      const LogSite *site = log_site(x, st);
      for (size_t i = 0; i < st->field_count; i++) {
        emit_expr(s, x, st->fields[i], LOG_AT + 32u * (uint32_t)i, 0);
      }
      ic(s, site->name); ic(s, (uint32_t)strlen(st->name)); ic(s, site->types);
      ic(s, LOG_AT); ic(s, (uint32_t)st->field_count); call(s, F_LOG);
      return;
    }
    case IR_STMT_CALL: /* kind 0: transfer, kind 1: transferFrom; 0 back is TOKEN_CALL */
      emit_expr(s, x, st->expr, TOKEN_AT, 0);
      for (size_t i = 0; i < st->field_count; i++) {
        emit_expr(s, x, st->fields[i], ARG_AT + 32u * (uint32_t)i, 0);
      }
      ic(s, strcmp(st->name, "transfer") == 0 ? 0 : 1);
      ic(s, TOKEN_AT); ic(s, ARG_AT); ic(s, ARG_AT + 32); ic(s, ARG_AT + 64); call(s, F_TOKEN);
      put(s, W_OP_I32_EQZ);
      open_block(s, W_OP_IF); ic(s, IR_REFUSAL_TOKEN_CALL); put(s, W_OP_RETURN); put(s, W_OP_END);
      return;
    case IR_STMT_ALLOC:
    case IR_STMT_WHILE: return; /* refused by scan_stmt */
  }
}

static void emit_block(Sink *s, const Ctx *x, IrBlock b) {
  for (size_t i = 0; i < b.count; i++) emit_stmt(s, x, b.items[i]);
}

/* 1 on the stack when the argument word at A is out of the range of T. */
static int dirty_test(Sink *s, IrScalar t, uint32_t a) {
  switch (t) {
    case IR_SCALAR_NAT:
    case IR_SCALAR_FLAG:
      ic(s, a); ld64(s, 8); ic(s, a); ld64(s, 16); put(s, W_OP_I64_OR);
      ic(s, a); ld64(s, 24); put(s, W_OP_I64_OR); put(s, W_OP_I64_EQZ); put(s, W_OP_I32_EQZ);
      if (t == IR_SCALAR_FLAG) { ic(s, a); ld64(s, 0); lc(s, 1); put(s, W_OP_I64_GT_U); put(s, W_OP_I32_OR); }
      return 1;
    case IR_SCALAR_ADDR:
      ic(s, a); ld64(s, 24); ic(s, a); ld64(s, 16); lc(s, 32); put(s, W_OP_I64_SHR_U);
      put(s, W_OP_I64_OR); put(s, W_OP_I64_EQZ); put(s, W_OP_I32_EQZ);
      return 1;
    case IR_SCALAR_U256:
    case IR_SCALAR_BYTES32: return 0;
  }
  return 0;
}

static void entry_body(Sink *s, const Ctx *x, const IrFunc *fn) {
  static const unsigned one_i32[1][2] = {{1, 0}};
  locals(s, fn->local_count > 0 ? 1 : 0, one_i32);
  for (size_t k = 0; k < fn->param_count; k++) {
    uint32_t a = IO_ARGS + 32u * (uint32_t)k;
    if (dirty_test(s, fn->params[k], a)) {
      open_block(s, W_OP_IF); ic(s, IR_REFUSAL_DIRTY_ARG); put(s, W_OP_RETURN); put(s, W_OP_END);
    }
  }
  if (fn->local_count > 0) {
    ic(s, 0); ls(s, 0);
    open_block(s, W_OP_BLOCK); open_block(s, W_OP_LOOP);
    exit_ge(s, 0, fn->local_count);
    ic(s, x->frame); lg(s, 0); ic(s, 5); put(s, W_OP_I32_SHL); put(s, W_OP_I32_ADD);
    call(s, F_ZERO);
    inc(s, 0);
    loop_back(s);
  }
  for (uint32_t k = 0; k < fn->param_count; k++) {
    ic(s, local_at(x, k)); ic(s, IO_ARGS + 32u * k); call(s, F_COPY);
  }
  emit_block(s, x, fn->body);
  ic(s, 0);
  put(s, W_OP_END);
}

static void init_body(Sink *s, const Ctx *x) {
  static const unsigned none[1][2] = {{0, 0}};
  locals(s, 0, none);
  for (size_t i = 0; i < x->c->pair_count; i++) {
    store_word(s, slot(x, 0), x->c->pairs[i].slot);
    store_word(s, slot(x, 1), x->c->pairs[i].val);
    ic(s, slot(x, 0)); ic(s, slot(x, 1)); call(s, F_SSTORE);
  }
  ic(s, 0);
  put(s, W_OP_END);
}

/* ---- sections ---- */

static void p_body(Sink *s, const Ctx *x, size_t k) {
  if (k < HELPERS) helper(s, k);
  else if (k == HELPERS) init_body(s, x);
  else entry_body(s, x, &x->c->prog.funcs[k - HELPERS - 1]);
}

static void p_types(Sink *s, const Ctx *x, size_t k) {
  (void)x; (void)k;
  uleb(s, TYPES);
  for (size_t t = 0; t < TYPES; t++) {
    size_t n = strlen(fn_types[t].params);
    put(s, 0x60);
    uleb(s, n);
    for (size_t i = 0; i < n; i++) put(s, fn_types[t].params[i] == 'l' ? 0x7E : 0x7F);
    uleb(s, (uint64_t)fn_types[t].result);
    if (fn_types[t].result) put(s, 0x7F);
  }
}

static void p_imports(Sink *s, const Ctx *x, size_t k) {
  (void)x; (void)k;
  uleb(s, IMPORTS);
  for (size_t i = 0; i < IMPORTS; i++) {
    name(s, "env"); name(s, import_names[i]); put(s, 0x00); uleb(s, func_type[i]);
  }
}

static void p_funcs(Sink *s, const Ctx *x, size_t k) {
  (void)k;
  uleb(s, HELPERS + 1 + x->c->prog.func_count);
  for (size_t i = IMPORTS; i <= F_INIT; i++) uleb(s, func_type[i]);
  for (size_t i = 0; i < x->c->prog.func_count; i++) uleb(s, T_R);
}

static void p_memory(Sink *s, const Ctx *x, size_t k) {
  (void)k;
  uleb(s, 1); put(s, 0x01); uleb(s, x->pages); uleb(s, x->pages);
}

static void p_globals(Sink *s, const Ctx *x, size_t k) {
  (void)x; (void)k;
  uleb(s, 2);
  put(s, 0x7F); put(s, 0x00); ic(s, IO_ARGS); put(s, W_OP_END);
  put(s, 0x7F); put(s, 0x00); ic(s, IO_RET); put(s, W_OP_END);
}

static void p_exports(Sink *s, const Ctx *x, size_t k) {
  (void)k;
  uleb(s, 4 + x->c->prog.func_count);
  name(s, "memory"); put(s, 0x02); uleb(s, 0);
  name(s, "__args_ptr"); put(s, 0x03); uleb(s, 0);
  name(s, "__ret_ptr"); put(s, 0x03); uleb(s, 1);
  name(s, "__init"); put(s, 0x00); uleb(s, F_INIT);
  for (size_t i = 0; i < x->c->prog.func_count; i++) {
    name(s, x->c->prog.funcs[i].name); put(s, 0x00); uleb(s, F_INIT + 1 + i);
  }
}

static void p_code(Sink *s, const Ctx *x, size_t k) {
  (void)k;
  size_t n = HELPERS + 1 + x->c->prog.func_count;
  uleb(s, n);
  for (size_t i = 0; i < n; i++) sized(s, x, p_body, i);
}

static void p_data(Sink *s, const Ctx *x, size_t k) {
  (void)k;
  uleb(s, 1); uleb(s, 0); ic(s, RC_AT); put(s, W_OP_END);
  uleb(s, (NAMES_AT - RC_AT) + x->names_len);
  for (size_t i = 0; i < 24; i++) {
    for (unsigned m = 0; m < 8; m++) put(s, (unsigned)(round_constants[i] >> (8 * m)));
  }
  for (size_t i = 0; i < x->log_count; i++) {
    const IrStmt *st = x->logs[i].at;
    for (const char *p = st->name; *p != '\0'; p++) put(s, (unsigned char)*p);
    for (size_t f = 0; f < st->field_count; f++) put(s, (unsigned)st->types[f]);
  }
}

static void section(Sink *s, const Ctx *x, unsigned id, Part part) {
  put(s, id);
  sized(s, x, part, 0);
}

/* ---- the scan: refuse what the module cannot hold, then lay out memory ---- */

static uint32_t need(const IrExpr *e) { /* the slots that emit_expr uses from D */
  uint32_t l, r;
  switch (e->kind) {
    case IR_EXPR_SLOAD: l = need(e->left); return 1 + l;
    case IR_EXPR_BINARY:
      l = 1 + need(e->left);
      r = 2 + need(e->right);
      return l > r ? l : r;
    case IR_EXPR_CONST:
    case IR_EXPR_LOCAL:
    case IR_EXPR_WORD:
    case IR_EXPR_ENV:
    case IR_EXPR_LOAD: return 0;
  }
  return 0;
}

static const char *scan_expr(const IrExpr *e, uint32_t base, uint32_t local_count) {
  switch (e->kind) {
    case IR_EXPR_LOAD: return "a heap load";
    case IR_EXPR_LOCAL: return e->local < local_count ? NULL : "a local out of the frame";
    case IR_EXPR_SLOAD: return base + need(e) <= EXPR_SLOTS ? scan_expr(e->left, 0, local_count) : "an expression too deep";
    case IR_EXPR_BINARY: {
      const char *why = base + need(e) <= EXPR_SLOTS ? scan_expr(e->left, 0, local_count) : "an expression too deep";
      return why != NULL ? why : scan_expr(e->right, 0, local_count);
    }
    case IR_EXPR_CONST:
    case IR_EXPR_WORD:
    case IR_EXPR_ENV: return NULL;
  }
  return NULL;
}

static const char *scan_block(Ctx *x, IrBlock b, uint32_t local_count);

static const char *scan_fields(const IrStmt *st, uint32_t local_count) {
  for (size_t i = 0; i < st->field_count; i++) {
    const char *why = scan_expr(st->fields[i], 0, local_count);
    if (why != NULL) return why;
  }
  return NULL;
}

static const char *scan_stmt(Ctx *x, const IrStmt *st, uint32_t n) {
  const char *why = NULL;
  switch (st->kind) {
    case IR_STMT_SET: return st->local < n ? scan_expr(st->expr, 0, n) : "a local out of the frame";
    case IR_STMT_IF:
      why = scan_expr(st->expr, 1, n);
      why = why != NULL ? why : scan_block(x, st->body, n);
      return why != NULL ? why : scan_block(x, st->otherwise, n);
    case IR_STMT_REPEAT:
      why = st->counter < n ? scan_expr(st->expr, 0, n) : "a counter out of the frame";
      return why != NULL ? why : scan_block(x, st->body, n);
    case IR_STMT_RETURN: return scan_expr(st->expr, 0, n);
    case IR_STMT_SSTORE:
      why = scan_expr(st->value, 1, n);
      return why != NULL ? why : scan_expr(st->expr, 2, n);
    case IR_STMT_REFUSE:
    case IR_STMT_STOP: return NULL;
    case IR_STMT_LOG:
      if (st->field_count > LOG_MAX || x->log_count >= LOGS_MAX) return "an event too large";
      x->logs[x->log_count].at = st;
      x->logs[x->log_count].name = NAMES_AT + x->names_len;
      x->names_len += (uint32_t)strlen(st->name);
      x->logs[x->log_count].types = NAMES_AT + x->names_len;
      x->names_len += (uint32_t)st->field_count;
      x->log_count++;
      return scan_fields(st, n);
    case IR_STMT_CALL:
      if (!((strcmp(st->name, "transfer") == 0 && st->field_count == 2) ||
            (strcmp(st->name, "transferFrom") == 0 && st->field_count == 3))) {
        return "a token call that is not transfer or transferFrom";
      }
      why = scan_expr(st->expr, 0, n);
      return why != NULL ? why : scan_fields(st, n);
    case IR_STMT_ALLOC: return "a heap block";
    case IR_STMT_WHILE: return "a while loop";
  }
  return NULL;
}

static const char *scan_block(Ctx *x, IrBlock b, uint32_t local_count) {
  for (size_t i = 0; i < b.count; i++) {
    const char *why = scan_stmt(x, b.items[i], local_count);
    if (why != NULL) return why;
  }
  return NULL;
}

static int reserved(const char *text) {
  return strcmp(text, "memory") == 0 || strcmp(text, "__args_ptr") == 0 ||
         strcmp(text, "__ret_ptr") == 0 || strcmp(text, "__init") == 0;
}

static const char *scan(Ctx *x) {
  uint32_t frame_words = 1; /* at least one frame word before the expression slots */
  for (size_t i = 0; i < x->c->prog.func_count; i++) {
    const IrFunc *fn = &x->c->prog.funcs[i];
    if (fn->param_count > PARAMS_MAX) return "more than 32 parameters";
    if (fn->local_count > LOCALS_MAX || fn->local_count < fn->param_count) return "a frame too large";
    if (reserved(fn->name)) return "an entry name that the module reserves";
    const char *why = scan_block(x, fn->body, fn->local_count);
    if (why != NULL) return why;
    frame_words = fn->local_count > frame_words ? fn->local_count : frame_words;
  }
  x->frame = (NAMES_AT + x->names_len + 31u) & ~31u;
  x->expr = x->frame + 32u * frame_words;
  x->pages = (x->expr + 32u * EXPR_SLOTS + 65535u) / 65536u;
  return x->pages <= PAGES_MAX ? NULL : "a memory larger than 64 pages";
}

static void module(Sink *s, const Ctx *x) {
  static const unsigned char header[8] = {0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00};
  for (size_t i = 0; i < 8; i++) put(s, header[i]);
  section(s, x, 1, p_types);
  section(s, x, 2, p_imports);
  section(s, x, 3, p_funcs);
  section(s, x, 5, p_memory);
  section(s, x, 6, p_globals);
  section(s, x, 7, p_exports);
  section(s, x, 10, p_code);
  section(s, x, 11, p_data);
}

int wasm_build(const LowerContract *c, FILE *out, Diag *diag) {
  Ctx x;
  memset(&x, 0, sizeof x);
  x.c = c;
  const char *why = scan(&x);
  if (why != NULL) {
    return diag_fail(diag, "REFUSE_LOWER", NULL, "the wasm target cannot hold %s", why) + 1;
  }
  Sink s = {out, 0};
  module(&s, &x);
  if (fflush(out) != 0 || ferror(out)) {
    return diag_fail(diag, "IO_WRITE", NULL, "cannot write the wasm module") + 2;
  }
  return 0;
}
