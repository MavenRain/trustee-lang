/* The EVM back end. Slice K4 builds the lowering and the contract code.
   Slice K1 keeps the target interface and the ABI selectors. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "asm.h"
#include "evm.h"
#include "keccak.h"
#include "target.h"

enum { EVM_SIGNATURE = 256 };

const char target_name[] = "evm";

/* The ABI type name of a scalar (C-K4-6). */
static const char *abi_type(IrScalar s) {
  switch (s) {
  case IR_SCALAR_NAT: return "uint64";
  case IR_SCALAR_FLAG: return "bool";
  case IR_SCALAR_U256: return "uint256";
  case IR_SCALAR_ADDR: return "address";
  case IR_SCALAR_BYTES32: return "bytes32";
  }
  return "uint256";
}

const char *evm_abi_type(IrScalar s) {
  return abi_type(s);
}

/* NAME(TYPE,...) with the ABI type of each of the COUNT TYPES: Nat =
   uint64, Flag = bool, U256 = uint256, Addr = address (an entry, a view or
   an event, C-K4c-4). Returns the length, or 0 when it does not fit. */
static size_t signature_of(char *text, size_t capacity, const char *name, const IrScalar *types, size_t count) {
  int used = snprintf(text, capacity, "%s(", name);
  for (size_t i = 0; used > 0 && (size_t)used < capacity && i < count; i++) {
    used += snprintf(text + used, capacity - (size_t)used, "%s%s", i == 0 ? "" : ",", abi_type(types[i]));
  }
  if (used > 0 && (size_t)used < capacity) used += snprintf(text + used, capacity - (size_t)used, ")");
  return used > 0 && (size_t)used < capacity ? (size_t)used : 0;
}

static size_t signature(char *text, const IrFunc *fn) {
  return signature_of(text, EVM_SIGNATURE, fn->name, fn->params, fn->param_count);
}

/* Event names are not limited by the entry selector's signature buffer. */
static EvmBuild event_topic(const IrStmt *s, unsigned char topic[32]) {
  size_t name_size = strlen(s->name);
  /* Each ABI type is at most seven bytes, plus its comma. */
  if (name_size > SIZE_MAX - 3u || s->field_count > (SIZE_MAX - name_size - 3u) / 8u)
    return EVM_BUILD_SIZE;
  size_t capacity = name_size + 3u + 8u * s->field_count;
  char *text = malloc(capacity);
  if (text == NULL) return EVM_BUILD_OOM;
  size_t size = signature_of(text, capacity, s->name, s->types, s->field_count);
  if (size > 0) keccak256((const unsigned char *)text, size, topic);
  free(text);
  return size > 0 ? EVM_BUILD_OK : EVM_BUILD_IR;
}

EvmBuild evm_abi_line(const char *kind, const char *name, const IrScalar *types, size_t count, FILE *out) {
  int event = strcmp(kind, "event") == 0;
  size_t name_size = strlen(name);
  if (name_size > SIZE_MAX - 3u || count > (SIZE_MAX - name_size - 3u) / 8u) return EVM_BUILD_SIZE;
  size_t capacity = name_size + 3u + 8u * count;
  char *text = malloc(capacity);
  if (text == NULL) return EVM_BUILD_OOM;
  size_t size = signature_of(text, capacity, name, types, count);
  int fits = size > 0 && (event || size < EVM_SIGNATURE);
  unsigned char digest[32];
  if (fits) {
    keccak256((const unsigned char *)text, size, digest);
    fputs("0x", out);
    for (size_t i = 0; i < (event ? 32u : 4u); i++) fprintf(out, "%02x", digest[i]);
    fprintf(out, " %s %s\n", text, kind);
  }
  free(text);
  return size == 0 ? EVM_BUILD_IR : !fits ? EVM_BUILD_SIGNATURE : ferror(out) ? EVM_BUILD_WRITE : EVM_BUILD_OK;
}

int target_abi_line(const IrFunc *fn, FILE *out, FILE *err) {
  char text[EVM_SIGNATURE];
  size_t size = signature(text, fn);
  if (size == 0) {
    fprintf(err, "langc: EVM_SIGNATURE: %s: the signature is longer than %d bytes\n", fn->name, EVM_SIGNATURE - 1);
    return 0;
  }
  unsigned char digest[32];
  keccak256((const unsigned char *)text, size, digest);
  fprintf(out, "%s 0x%02x%02x%02x%02x\n", fn->name, digest[0], digest[1], digest[2], digest[3]);
  return 1;
}

/* The selector of FN (C-K4-11): the first 4 bytes of the keccak256 of its
   signature, as a number. Returns 0 when the signature does not fit. */
static int selector(const IrFunc *fn, uint64_t *out) {
  char text[EVM_SIGNATURE];
  unsigned char digest[32];
  size_t size = signature(text, fn);
  if (size == 0) return 0;
  keccak256((const unsigned char *)text, size, digest);
  *out = (uint64_t)digest[0] << 24 | (uint64_t)digest[1] << 16 | (uint64_t)digest[2] << 8 | digest[3];
  return 1;
}

/* The number of low bits that a clean argument word can use (C-K4-6).
   256 = all words are clean. */
static unsigned scalar_bits(IrScalar s) {
  switch (s) {
  case IR_SCALAR_NAT: return 64;
  case IR_SCALAR_FLAG: return 1;
  case IR_SCALAR_U256: return 256;
  case IR_SCALAR_ADDR: return 160;
  case IR_SCALAR_BYTES32: return 256;
  }
  return 256;
}

int target_write(const IrProgram *prog, TargetPart part, FILE *out, FILE *err) {
  (void)prog;
  (void)part;
  (void)out;
  fputs("langc: PLANNED: -: the evm back end is not built yet (slice K4)\n", err);
  return 0;
}

/* IR to EVM (C-K4b-1, C-K4b-7). Local k is the memory word at 32 * k. The
   two words after the locals of an entry are a scratch for KECCAK: it uses
   it only after both operands are on the stack. The words after the
   scratch are the data of a LOG (C-K4-13). */
typedef struct {
  Asm *a;
  uint64_t scratch;
  Label refuse;
  EvmBuild failure;
} Emit;

/* Selector of Solidity custom error Refusal(uint256): cast sig 'Refusal(uint256)' (Q-S4-9). */
#define REFUSAL_SELECTOR 0xf9f116ecu

static void emit_ops(Asm *a, const Op *ops, size_t count) {
  for (size_t i = 0; i < count; i++) asm_op(a, ops[i]);
}

/* Shared refusal body after JUMPDEST: the uint256 code word is on top of the
   stack. Writes the 4-byte Refusal(uint256) selector at memory 0 and the
   32-byte code at memory 4, then reverts with 36 bytes (Q-S4-9). */
static void emit_refusal(Asm *a) {
  asm_push(a, REFUSAL_SELECTOR);
  asm_push(a, 224);
  emit_ops(a, (const Op[]){EVM_OP_SHL, EVM_OP_PUSH0, EVM_OP_MSTORE}, 3);
  asm_push(a, 4);
  asm_op(a, EVM_OP_MSTORE);
  asm_push(a, 36);
  emit_ops(a, (const Op[]){EVM_OP_PUSH0, EVM_OP_REVERT}, 2);
}

/* Conditional jump to the shared refusal block with CODE when the top stack
   word is not zero. Pops CODE on the fall-through path. */
static void emit_refuse_if(Emit *e, IrRefusal code) {
  Asm *a = e->a;
  asm_push(a, code);
  asm_op(a, EVM_OP_SWAP1);
  asm_jump_if(a, e->refuse);
  asm_op(a, EVM_OP_POP);
}

static int emit_expr(Emit *e, const IrExpr *x);

/* RIGHT, then LEFT on top: the EVM operand order of SUB, DIV, LT and GT. */
static int emit_operands(Emit *e, const IrExpr *x) {
  return emit_expr(e, x->right) && emit_expr(e, x->left);
}

static void emit_load(Asm *a, uint64_t at) {
  asm_push(a, at);
  asm_op(a, EVM_OP_MLOAD);
}

static void emit_store(Asm *a, uint64_t at) {
  asm_push(a, at);
  asm_op(a, EVM_OP_MSTORE);
}

static int emit_binary(Emit *e, const IrExpr *x) {
  static const Op sub_sat[] = {EVM_OP_DUP2,  EVM_OP_DUP2,  EVM_OP_SUB,    EVM_OP_SWAP2,
                               EVM_OP_SWAP1, EVM_OP_LT,    EVM_OP_ISZERO, EVM_OP_MUL};
  static const Op min[] = {EVM_OP_DUP2,   EVM_OP_DUP2,  EVM_OP_SUB,   EVM_OP_SWAP2, EVM_OP_DUP2,
                           EVM_OP_LT,     EVM_OP_ISZERO, EVM_OP_SWAP2, EVM_OP_SWAP1, EVM_OP_SWAP2,
                           EVM_OP_MUL,    EVM_OP_SWAP1, EVM_OP_SUB};
  Asm *a = e->a;
  if (!emit_operands(e, x)) return 0;
  switch (x->op) {
  case IR_OP_ADD: asm_op(a, EVM_OP_ADD); asm_push(a, UINT64_MAX); asm_op(a, EVM_OP_AND); return 1;
  case IR_OP_WORD_ADD: asm_op(a, EVM_OP_ADD); return 1;
  case IR_OP_WORD_MUL: asm_op(a, EVM_OP_MUL); return 1;
  case IR_OP_DIV: asm_op(a, EVM_OP_DIV); return 1; /* NonZero divisor; EVM DIV is total */
  case IR_OP_MOD: asm_op(a, EVM_OP_MOD); return 1;
  case IR_OP_MUL: asm_op(a, EVM_OP_MUL); asm_push(a, UINT64_MAX); asm_op(a, EVM_OP_AND); return 1;
  case IR_OP_SUB: emit_ops(a, sub_sat, sizeof sub_sat / sizeof sub_sat[0]); return 1;
  case IR_OP_EQ: asm_op(a, EVM_OP_EQ); return 1;
  case IR_OP_LE: emit_ops(a, (const Op[]){EVM_OP_GT, EVM_OP_ISZERO}, 2); return 1;
  case IR_OP_LT: asm_op(a, EVM_OP_LT); return 1;
  case IR_OP_OR: asm_op(a, EVM_OP_OR); return 1;
  case IR_OP_MIN: emit_ops(a, min, sizeof min / sizeof min[0]); return 1;
  case IR_OP_ADD_CARRY:
  case IR_OP_MUL_CARRY:
    asm_op(a, x->op == IR_OP_ADD_CARRY ? EVM_OP_ADD : EVM_OP_MUL);
    asm_push(a, UINT64_MAX);
    asm_op(a, EVM_OP_LT);
    return 1;
  case IR_OP_KECCAK:
    /* LEFT is on top, and the preimage is LEFT followed by RIGHT. */
    emit_store(a, e->scratch);
    emit_store(a, e->scratch + 32);
    asm_push(a, 64);
    asm_push(a, e->scratch);
    asm_op(a, EVM_OP_SHA3);
    return 1;
  }
  return 0;
}

static int emit_expr(Emit *e, const IrExpr *x) {
  switch (x->kind) {
  case IR_EXPR_CONST: asm_push(e->a, x->value); return 1;
  case IR_EXPR_LOCAL: emit_load(e->a, 32u * (uint64_t)x->local); return 1;
  case IR_EXPR_BINARY: return emit_binary(e, x);
  case IR_EXPR_LOAD: return 0; /* no heap blocks on the EVM path */
  case IR_EXPR_WORD: asm_push_word(e->a, x->word); return 1;
  case IR_EXPR_ENV: asm_op(e->a, x->field == IR_ENV_NOW ? EVM_OP_TIMESTAMP : EVM_OP_CALLER); return 1;
  case IR_EXPR_SLOAD:
    if (!emit_expr(e, x->left)) return 0;
    asm_op(e->a, EVM_OP_SLOAD);
    return 1;
  }
  return 0;
}

static int emit_block(Emit *e, IrBlock b);

static int emit_stmt(Emit *e, const IrStmt *s) {
  Asm *a = e->a;
  switch (s->kind) {
  case IR_STMT_SET:
    if (!emit_expr(e, s->expr)) return 0;
    emit_store(a, 32u * (uint64_t)s->local);
    return 1;
  case IR_STMT_IF: {
    Label no = asm_label(a), end = asm_label(a);
    if (!emit_expr(e, s->expr)) return 0;
    asm_op(a, EVM_OP_ISZERO);
    asm_jump_if(a, no);
    if (!emit_block(e, s->body)) return 0;
    asm_jump(a, end);
    asm_jumpdest(a, no);
    if (!emit_block(e, s->otherwise)) return 0;
    asm_jumpdest(a, end);
    return 1;
  }
  case IR_STMT_SSTORE:
    if (!emit_expr(e, s->value) || !emit_expr(e, s->expr)) return 0;
    asm_op(a, EVM_OP_SSTORE);
    return 1;
  case IR_STMT_REFUSE:
    asm_push(a, s->code);
    asm_jump(a, e->refuse);
    return 1;
  case IR_STMT_STOP: asm_op(a, EVM_OP_STOP); return 1;
  case IR_STMT_RETURN: /* a view (C-K4-10): the word at memory 0, 32 bytes */
    if (!emit_expr(e, s->expr)) return 0;
    emit_ops(a, (const Op[]){EVM_OP_PUSH0, EVM_OP_MSTORE}, 2);
    asm_push(a, 32);
    emit_ops(a, (const Op[]){EVM_OP_PUSH0, EVM_OP_RETURN}, 2);
    return 1;
  case IR_STMT_LOG: { /* an event (C-K4-13): the field words after the scratch, then LOG1 */
    unsigned char topic[32];
    EvmBuild result = event_topic(s, topic);
    if (result != EVM_BUILD_OK) { e->failure = result; return 0; }
    for (size_t i = 0; i < s->field_count; i++) {
      if (!emit_expr(e, s->fields[i])) return 0;
      emit_store(a, e->scratch + 64u + 32u * (uint64_t)i);
    }
    asm_push_word(a, topic);
    asm_push(a, 32u * (uint64_t)s->field_count);
    asm_push(a, e->scratch + 64u);
    asm_op(a, EVM_OP_LOG1);
    return 1;
  }
  case IR_STMT_CALL: { /* a pay or a pull (C-K4-14, C-K4d-7): the call data after the scratch */
    unsigned char selector[32];
    uint64_t at = e->scratch + 64u;
    EvmBuild result = event_topic(s, selector);
    if (result != EVM_BUILD_OK) { e->failure = result; return 0; }
    asm_push_word(a, selector); /* bytes 0 to 3 stay; argument 0 writes over the other 28 */
    emit_store(a, at);
    for (size_t i = 0; i < s->field_count; i++) {
      if (!emit_expr(e, s->fields[i])) return 0;
      emit_store(a, at + 4u + 32u * (uint64_t)i);
    }
    asm_push(a, 32);
    asm_push(a, e->scratch);
    asm_push(a, 4u + 32u * (uint64_t)s->field_count);
    asm_push(a, at);
    asm_op(a, EVM_OP_PUSH0); /* 0 wei, capped gas (Q-S4-12, Q-S4-U12-2) */
    if (!emit_expr(e, s->expr)) return 0;
    asm_push(a, TOKEN_GAS_CAP);
    emit_ops(a, (const Op[]){EVM_OP_CALL, EVM_OP_ISZERO}, 2);
    emit_refuse_if(e, IR_REFUSAL_TOKEN_CALL);
    /* Success: 32 bytes of return data equal to 1, or no return data from a token with code. */
    asm_op(a, EVM_OP_RETURNDATASIZE);
    asm_push(a, 32);
    asm_op(a, EVM_OP_EQ);
    asm_push(a, e->scratch);
    asm_op(a, EVM_OP_MLOAD);
    asm_push(a, 1);
    emit_ops(a, (const Op[]){EVM_OP_EQ, EVM_OP_AND, EVM_OP_RETURNDATASIZE, EVM_OP_ISZERO}, 4);
    if (!emit_expr(e, s->expr)) return 0;
    emit_ops(a, (const Op[]){EVM_OP_EXTCODESIZE, EVM_OP_ISZERO, EVM_OP_ISZERO, EVM_OP_AND, EVM_OP_OR, EVM_OP_ISZERO}, 6);
    emit_refuse_if(e, IR_REFUSAL_TOKEN_CALL);
    return 1;
  }
  case IR_STMT_REPEAT: { /* as Wasm: the body sees the counter values N down to 1 */
    Label top = asm_label(a), end = asm_label(a);
    uint64_t at = 32u * (uint64_t)s->counter;
    if (!emit_expr(e, s->expr)) return 0;
    emit_store(a, at);
    asm_jumpdest(a, top);
    emit_load(a, at);
    asm_op(a, EVM_OP_ISZERO);
    asm_jump_if(a, end);
    if (!emit_block(e, s->body)) return 0;
    asm_push(a, 1);
    emit_load(a, at);
    asm_op(a, EVM_OP_SUB);
    emit_store(a, at);
    asm_jump(a, top);
    asm_jumpdest(a, end);
    return 1;
  }
  case IR_STMT_ALLOC:
  case IR_STMT_WHILE: return 0;
  }
  return 0;
}

static int emit_block(Emit *e, IrBlock b) {
  int ok = 1;
  for (size_t i = 0; ok && i < b.count; i++) ok = emit_stmt(e, b.items[i]);
  return ok;
}

/* Entry FN at label LABEL (C-K4b-1, Q-S4-10): pop the selector, refuse with
   BAD_CALLDATA on call data shorter than 4 + 32 * N, store argument word k at
   local k after the dirty-bit check (C-K4-6: a dirty word refuses with
   DIRTY_ARG), then run the body. The body of a view ends in RETURN (C-K4-10).
   Returns 0 on an IR form that the EVM back end does not lower. */
static int evm_entry(Emit *e, const IrFunc *fn, Label label) {
  Asm *a = e->a;
  e->scratch = 32u * (uint64_t)fn->local_count;
  asm_jumpdest(a, label);
  asm_op(a, EVM_OP_POP);
  asm_push(a, 4u + 32u * (uint64_t)fn->param_count);
  emit_ops(a, (const Op[]){EVM_OP_CALLDATASIZE, EVM_OP_LT}, 2);
  emit_refuse_if(e, IR_REFUSAL_BAD_CALLDATA);
  for (size_t k = 0; k < fn->param_count; k++) {
    unsigned bits = scalar_bits(fn->params[k]);
    asm_push(a, 4u + 32u * (uint64_t)k);
    asm_op(a, EVM_OP_CALLDATALOAD);
    if (bits < 256) {
      asm_op(a, EVM_OP_DUP1);
      asm_push(a, bits);
      asm_op(a, EVM_OP_SHR);
      emit_refuse_if(e, IR_REFUSAL_DIRTY_ARG);
    }
    emit_store(a, 32u * (uint64_t)k);
  }
  return emit_block(e, fn->body);
}

/* The runtime (C-K4b-1; slice K4c: the entries and the views, C-K4-10;
   S4 U4: Q-S4-9, Q-S4-10). The dispatcher head refuses with CALL_VALUE on a
   nonzero call value or with BAD_CALLDATA on call data shorter than 4 bytes
   (C-K4-11), puts the selector on the stack and jumps to function i (an entry
   or a view) at label FIRST + i on a match. An unknown selector falls through
   with UNKNOWN_SELECTOR to the single shared Refusal(uint256) REVERT block.
   The entries and the views come after it. No block reverts with Trap()
   (S4 U3, S1-1). */
static EvmBuild evm_runtime(Asm *a, const IrProgram *prog, Label first) {
  uint64_t hits[ASM_LABELS];
  if (prog->func_count > ASM_LABELS) return EVM_BUILD_SIZE;
  for (size_t i = 0; i < prog->func_count; i++) {
    if (!selector(&prog->funcs[i], &hits[i])) return EVM_BUILD_SIGNATURE;
    for (size_t j = 0; j < i; j++)
      if (hits[j] == hits[i]) return EVM_BUILD_SELECTOR;
  }
  Emit e = {a, 0, asm_label(a), EVM_BUILD_IR};
  asm_op(a, EVM_OP_CALLVALUE);
  emit_refuse_if(&e, IR_REFUSAL_CALL_VALUE);
  asm_push(a, 4);
  emit_ops(a, (const Op[]){EVM_OP_CALLDATASIZE, EVM_OP_LT}, 2);
  emit_refuse_if(&e, IR_REFUSAL_BAD_CALLDATA);
  asm_push(a, 0);
  asm_op(a, EVM_OP_CALLDATALOAD);
  asm_push(a, 224);
  asm_op(a, EVM_OP_SHR);
  for (size_t i = 0; i < prog->func_count; i++) {
    asm_op(a, EVM_OP_DUP1);
    asm_push(a, hits[i]);
    asm_op(a, EVM_OP_EQ);
    asm_jump_if(a, first + (Label)i);
  }
  asm_push(a, IR_REFUSAL_UNKNOWN_SELECTOR);
  asm_jumpdest(a, e.refuse);
  emit_refusal(a);
  int ok = 1;
  for (size_t i = 0; ok && i < prog->func_count; i++) ok = evm_entry(&e, &prog->funcs[i], first + (Label)i);
  return ok ? EVM_BUILD_OK : e.failure;
}

static int is_zero(const unsigned char *w) {
  for (int i = 0; i < 32; i++)
    if (w[i] != 0) return 0;
  return 1;
}

/* Slice K4a. The asm messages go to a null sink: the caller writes the
   diagnostic from the return code. */
EvmBuild evm_build(const IrProgram *prog, const unsigned char (*pairs)[64], size_t count, TargetPart part,
                   FILE *out) {
  Asm *a = calloc(3, sizeof(Asm));
  FILE *sink = fopen("/dev/null", "w");
  if (a == NULL || sink == NULL) {
    free(a);
    if (sink != NULL) fclose(sink);
    return EVM_BUILD_OOM;
  }
  Asm *stores = &a[0], *runtime = &a[1], *code = &a[2];
  Label first = prog->func_count > 0 ? asm_label(runtime) : 0;
  for (size_t i = 1; i < prog->func_count; i++) asm_label(runtime);
  EvmBuild built = evm_runtime(runtime, prog, first);
  if (built != EVM_BUILD_OK) {
    fclose(sink);
    free(a);
    return built;
  }
  for (size_t i = 0; part != TARGET_PART_RUNTIME && i < count; i++) {
    if (is_zero(pairs[i] + 32)) continue;
    asm_push_word(stores, pairs[i] + 32);
    asm_push_word(stores, pairs[i]);
    asm_op(stores, EVM_OP_SSTORE);
  }
  EvmBuild result = stores->full || !asm_finish(runtime, sink) || runtime->size > ASM_RUNTIME_MAX
                        || (part != TARGET_PART_RUNTIME && !asm_creation_store(code, stores, runtime, sink))
                        ? EVM_BUILD_SIZE
                    : out == NULL || asm_write_hex(part == TARGET_PART_RUNTIME ? runtime : code, out, sink)
                        ? EVM_BUILD_OK : EVM_BUILD_WRITE;
  fclose(sink);
  free(a);
  return result;
}

/* Conservative Shanghai/EIP-2929 opcode costs for the IR cost walk
   (S4 U12, Q-S4-12). */
enum {
  GAS_SLOAD = 2100,
  GAS_SSTORE = 22100,
  GAS_CALL_ACCESS = 2600,
  GAS_EXTCODESIZE = 2600,
  GAS_LOG1_BASE = 750,
  GAS_LOG_WORD = 256,
  GAS_KECCAK_64 = 42,
  GAS_REFUSAL_BLOCK = 26,
  GAS_REFUSE_CHECK = 21,
  GAS_DISPATCH_HEAD = 63,
  GAS_SELECTOR_STEP = 22
};

static uint64_t gas_add(uint64_t a, uint64_t b) {
  return a > UINT64_MAX - b ? UINT64_MAX : a + b;
}

static uint64_t gas_mul(uint64_t a, uint64_t b) {
  return b != 0 && a > UINT64_MAX / b ? UINT64_MAX : a * b;
}

static uint64_t gas_max(uint64_t a, uint64_t b) {
  return a >= b ? a : b;
}

static uint64_t cost_op(IrOp op) {
  switch (op) {
  case IR_OP_ADD: return 9u;
  case IR_OP_SUB: return 26u;
  case IR_OP_MUL: return 11u;
  case IR_OP_EQ: return 3u;
  case IR_OP_LE: return 6u;
  case IR_OP_ADD_CARRY: return 9u;
  case IR_OP_MUL_CARRY: return 11u;
  case IR_OP_OR: return 3u;
  case IR_OP_LT: return 3u;
  case IR_OP_DIV: return 5u;
  case IR_OP_MIN: return 41u;
  case IR_OP_KECCAK: return 18u + (uint64_t)GAS_KECCAK_64;
  case IR_OP_WORD_ADD: return 3u;
  case IR_OP_MOD: return 5u;
  case IR_OP_WORD_MUL: return 5u;
  }
  return 0u;
}

static uint64_t cost_expr(const IrExpr *x) {
  if (x == NULL) return 0u;
  switch (x->kind) {
  case IR_EXPR_CONST: return 3u;
  case IR_EXPR_LOCAL: return 6u;
  case IR_EXPR_BINARY: return gas_add(gas_add(cost_expr(x->right), cost_expr(x->left)), cost_op(x->op));
  case IR_EXPR_LOAD: return 0u;
  case IR_EXPR_WORD: return 3u;
  case IR_EXPR_ENV: return 2u;
  case IR_EXPR_SLOAD: return gas_add(cost_expr(x->left), (uint64_t)GAS_SLOAD);
  }
  return 0u;
}

static uint64_t cost_block(IrBlock b, uint64_t *max_words, uint64_t locals);

static uint64_t cost_stmt(const IrStmt *s, uint64_t *max_words, uint64_t locals) {
  if (s == NULL) return 0u;
  switch (s->kind) {
  case IR_STMT_SET:
    return gas_add(cost_expr(s->expr), 6u);
  case IR_STMT_IF: {
    uint64_t cond = gas_add(cost_expr(s->expr), 16u);
    uint64_t yes = gas_add(cost_block(s->body, max_words, locals), 12u);
    uint64_t no = gas_add(cost_block(s->otherwise, max_words, locals), 2u);
    return gas_add(cond, gas_max(yes, no));
  }
  case IR_STMT_SSTORE:
    return gas_add(gas_add(cost_expr(s->value), cost_expr(s->expr)), (uint64_t)GAS_SSTORE);
  case IR_STMT_REFUSE:
    return gas_add(14u, (uint64_t)GAS_REFUSAL_BLOCK);
  case IR_STMT_STOP:
    return 0u;
  case IR_STMT_RETURN:
    return gas_add(cost_expr(s->expr), 10u);
  case IR_STMT_LOG: {
    uint64_t need = gas_add(gas_add(locals, 2u), (uint64_t)s->field_count);
    if (need > *max_words) *max_words = need;
    uint64_t total = gas_add(9u + (uint64_t)GAS_LOG1_BASE, gas_mul((uint64_t)GAS_LOG_WORD, (uint64_t)s->field_count));
    for (size_t i = 0; i < s->field_count; i++)
      total = gas_add(total, gas_add(cost_expr(s->fields[i]), 6u));
    return total;
  }
  case IR_STMT_CALL: {
    uint64_t need = gas_add(gas_add(locals, 3u), (uint64_t)s->field_count);
    if (need > *max_words) *max_words = need;
    uint64_t expr_cost = cost_expr(s->expr);
    uint64_t call_cost = gas_add((uint64_t)GAS_CALL_ACCESS, (uint64_t)TOKEN_GAS_CAP);
    uint64_t total = gas_add(gas_add(114u + (uint64_t)GAS_EXTCODESIZE, call_cost), gas_mul(2u, expr_cost));
    for (size_t i = 0; i < s->field_count; i++)
      total = gas_add(total, gas_add(cost_expr(s->fields[i]), 6u));
    return total;
  }
  case IR_STMT_REPEAT: {
    uint64_t setup = gas_add(cost_expr(s->expr), 30u);
    uint64_t iter = gas_add(cost_block(s->body, max_words, locals), 52u);
    return gas_add(setup, gas_mul((uint64_t)LIST_MAX, iter));
  }
  case IR_STMT_ALLOC:
  case IR_STMT_WHILE:
    return 0u;
  }
  return 0u;
}

static uint64_t cost_block(IrBlock b, uint64_t *max_words, uint64_t locals) {
  uint64_t total = 0u;
  for (size_t i = 0; i < b.count; i++)
    total = gas_add(total, cost_stmt(b.items[i], max_words, locals));
  return total;
}

uint64_t evm_gas_bound(const IrProgram *prog, size_t index) {
  if (prog == NULL || index >= prog->func_count) return 0u;
  const IrFunc *fn = &prog->funcs[index];
  uint64_t locals = (uint64_t)fn->local_count;
  uint64_t max_words = gas_add(locals, 2u);
  uint64_t total = gas_add((uint64_t)GAS_DISPATCH_HEAD,
                           gas_mul((uint64_t)GAS_SELECTOR_STEP, (uint64_t)index + 1u));
  total = gas_add(total, 11u + (uint64_t)GAS_REFUSE_CHECK); /* JUMPDEST POP push CALLDATASIZE LT refuse_if */
  for (size_t k = 0; k < fn->param_count; k++) {
    total = gas_add(total, 12u); /* CALLDATALOAD + MSTORE */
    if (scalar_bits(fn->params[k]) < 256u)
      total = gas_add(total, 9u + (uint64_t)GAS_REFUSE_CHECK); /* DUP1 push SHR refuse_if */
  }
  total = gas_add(total, cost_block(fn->body, &max_words, locals));
  uint64_t mem_gas = gas_add(gas_mul(3u, max_words), gas_mul(max_words, max_words) / 512u);
  total = gas_add(total, mem_gas);
  return gas_add(total, (uint64_t)GAS_REFUSAL_BLOCK);
}
