/* evmscantool (S4 U12, Q-S4-11): an opcode walk over EVM bytecode.

   usage: evmscantool RUNTIME.hex [CREATION.hex]

   The walk skips the immediate bytes of PUSH1 to PUSH32 (0x60 to 0x7f). It
   fails on INVALID (0xfe), on an undefined Shanghai opcode, on a truncated
   PUSH, on any PUSH4 to PUSH32 of 0xae96083a (Trap()) or 0x4e487b71
   (Panic(uint256)) (shifted or zero-padded), and on a REVERT outside a pinned
   block starting at a decoded instruction boundary.

   The runtime code must hold exactly one REVERT, at the end of the shared
   Refusal(uint256) block (Q-S4-9, src/evm.c emit_refusal). The creation code
   must have a non-empty init prefix ending with the runtime code. Its init
   part may hold at most one REVERT, at the end of the empty-data call-value
   block JUMPDEST PUSH0 PUSH0 REVERT.

   Exit 0: the scan passes. Exit 1: the scan fails. Exit 2: usage or input. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
  SCAN_OK,
  SCAN_INVALID,
  SCAN_UNDEFINED,
  SCAN_TRUNCATED,
  SCAN_TRAP,
  SCAN_PANIC,
  SCAN_REVERT_PLACE,
  SCAN_REVERT_COUNT,
  SCAN_SUFFIX,
  SCAN_EMPTY_INIT
} Scan;

typedef struct {
  Scan scan;
  size_t at;
  size_t reverts;
} Walk;

/* JUMPDEST PUSH4 0xf9f116ec PUSH1 224 SHL PUSH0 MSTORE PUSH1 4 MSTORE PUSH1 36 PUSH0 REVERT */
static const unsigned char REFUSAL_BLOCK[] = {0x5b, 0x63, 0xf9, 0xf1, 0x16, 0xec, 0x60, 0xe0, 0x1b,
                                              0x5f, 0x52, 0x60, 0x04, 0x52, 0x60, 0x24, 0x5f, 0xfd};
/* JUMPDEST PUSH0 PUSH0 REVERT */
static const unsigned char CALLVALUE_BLOCK[] = {0x5b, 0x5f, 0x5f, 0xfd};
static const unsigned char TRAP_SELECTOR[] = {0xae, 0x96, 0x08, 0x3a};
static const unsigned char PANIC_SELECTOR[] = {0x4e, 0x48, 0x7b, 0x71};

static const char *scan_text(Scan s) {
  switch (s) {
  case SCAN_OK: return "ok";
  case SCAN_INVALID: return "INVALID opcode 0xfe";
  case SCAN_UNDEFINED: return "undefined opcode";
  case SCAN_TRUNCATED: return "truncated PUSH";
  case SCAN_TRAP: return "Trap() selector 0xae96083a";
  case SCAN_PANIC: return "Panic(uint256) selector 0x4e487b71";
  case SCAN_REVERT_PLACE: return "REVERT outside the pinned block";
  case SCAN_REVERT_COUNT: return "REVERT count";
  case SCAN_SUFFIX: return "creation code does not end with the runtime code";
  case SCAN_EMPTY_INIT: return "empty creation init prefix";
  }
  return "unknown";
}

/* The opcodes of the Shanghai fork, without INVALID (0xfe). */
static int defined(unsigned op) {
  return op <= 0x0bu || (op >= 0x10u && op <= 0x1du) || op == 0x20u || (op >= 0x30u && op <= 0x48u)
         || (op >= 0x50u && op <= 0x5bu) || (op >= 0x5fu && op <= 0xa4u) || (op >= 0xf0u && op <= 0xf5u)
         || op == 0xfau || op == 0xfdu || op == 0xffu;
}

/* 1 when the PUSH at I of WIDTH immediate bytes pushes SEL shifted left by
   0 to 28 zero bytes (with any leading zero padding). Assumes sel[0] != 0. */
static int selector_push(const unsigned char *code, size_t i, size_t width, const unsigned char *sel) {
  size_t off = 1;
  while (off <= width && code[i + off] == 0) off++;
  if (width + 1 - off < 4 || memcmp(code + i + off, sel, 4) != 0) return 0;
  for (size_t k = off + 4; k <= width; k++)
    if (code[i + k] != 0) return 0;
  return 1;
}

static Walk walk(const unsigned char *code, size_t size, const unsigned char *pin, size_t pin_size) {
  Walk w = {SCAN_OK, 0, 0};
  size_t i = 0, pin_end = 0;
  int has_pin = 0;
  while (w.scan == SCAN_OK && i < size) {
    unsigned op = code[i];
    size_t width = op >= 0x60u && op <= 0x7fu ? (size_t)(op - 0x5fu) : 0;
    w.at = i;
    if (pin_size > 0 && size - i >= pin_size && memcmp(code + i, pin, pin_size) == 0) {
      has_pin = 1;
      pin_end = i + pin_size - 1;
    }
    if (op == 0xfeu) w.scan = SCAN_INVALID;
    else if (!defined(op)) w.scan = SCAN_UNDEFINED;
    else if (i + width >= size) w.scan = SCAN_TRUNCATED;
    else if (selector_push(code, i, width, TRAP_SELECTOR)) w.scan = SCAN_TRAP;
    else if (selector_push(code, i, width, PANIC_SELECTOR)) w.scan = SCAN_PANIC;
    else if (op == 0xfdu) {
      w.reverts++;
      if (!has_pin || i != pin_end) w.scan = SCAN_REVERT_PLACE;
    }
    i += 1 + width;
  }
  return w;
}

static int nibble(int c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The bytes of the hex text in PATH (an optional 0x, white space ignored).
   Returns NULL on an input error. */
static unsigned char *read_hex(const char *path, size_t *size) {
  FILE *in = fopen(path, "r");
  if (in == NULL) return NULL;
  size_t cap = 4096, n = 0;
  unsigned char *buf = malloc(cap);
  int ok = buf != NULL, high = -1, prev = 0, c;
  while (ok && (c = fgetc(in)) != EOF) {
    int v = nibble(c);
    if (c == 'x' && prev == '0' && n == 0 && high == 0) high = -1;
    else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
    } else if (v < 0) ok = 0;
    else if (high < 0) high = v;
    else {
      if (n == cap) {
        unsigned char *grown = realloc(buf, cap * 2);
        ok = grown != NULL;
        buf = grown != NULL ? grown : buf;
        cap = grown != NULL ? cap * 2 : cap;
      }
      if (ok) buf[n++] = (unsigned char)(high * 16 + v);
      high = -1;
    }
    prev = c;
  }
  fclose(in);
  if (!ok || high >= 0) {
    free(buf);
    return NULL;
  }
  *size = n;
  return buf;
}

int main(int argc, char **argv) {
  if (argc < 2 || argc > 3) {
    fprintf(stderr, "usage: evmscantool RUNTIME.hex [CREATION.hex]\n");
    return 2;
  }
  size_t rt_size = 0, cr_size = 0;
  unsigned char *rt = read_hex(argv[1], &rt_size);
  unsigned char *cr = argc == 3 ? read_hex(argv[2], &cr_size) : NULL;
  if (rt == NULL || rt_size == 0 || (argc == 3 && (cr == NULL || cr_size == 0))) {
    fprintf(stderr, "evmscantool: cannot read the hex input\n");
    free(rt);
    free(cr);
    return 2;
  }
  Walk r = walk(rt, rt_size, REFUSAL_BLOCK, sizeof REFUSAL_BLOCK);
  if (r.scan == SCAN_OK && r.reverts != 1) r.scan = SCAN_REVERT_COUNT;
  Walk c = {SCAN_OK, 0, 0};
  size_t init = cr_size >= rt_size ? cr_size - rt_size : 0;
  if (r.scan == SCAN_OK && cr != NULL) {
    if (cr_size < rt_size || memcmp(cr + init, rt, rt_size) != 0) c.scan = SCAN_SUFFIX;
    else if (init == 0) c.scan = SCAN_EMPTY_INIT;
    else c = walk(cr, init, CALLVALUE_BLOCK, sizeof CALLVALUE_BLOCK);
    if (c.scan == SCAN_OK && c.reverts > 1) c.scan = SCAN_REVERT_COUNT;
  }
  int pass = r.scan == SCAN_OK && c.scan == SCAN_OK;
  if (pass) printf("evmscan ok: runtime %zu bytes, 1 REVERT; creation %zu bytes\n", rt_size, cr_size);
  else if (r.scan != SCAN_OK) printf("evmscan FAIL runtime: %s at byte %zu (%zu REVERT)\n", scan_text(r.scan), r.at, r.reverts);
  else printf("evmscan FAIL creation: %s at byte %zu (%zu REVERT)\n", scan_text(c.scan), c.at, c.reverts);
  free(rt);
  free(cr);
  return pass ? 0 : 1;
}
