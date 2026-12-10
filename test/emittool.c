/* Execute emitted expressions with geth, including the map storage layout. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/evm.c"

static unsigned executions;

/* Run assembled bytecode with geth and match exact stdout+stderr against EXPECTED. */
static int run_evm(const char *name, Asm *a, const char *expected) {
  char command[2 * ASM_CAPACITY + 64];
  char got[256];
  size_t used = (size_t)snprintf(command, sizeof command, "evm --code ");
  executions++;
  if (!asm_finish(a, stderr)) { free(a); return 0; }
  for (size_t i = 0; i < a->size; i++)
    used += (size_t)snprintf(command + used, sizeof command - used, "%02x", a->code[i]);
  snprintf(command + used, sizeof command - used, " run 2>&1");
  FILE *pipe = popen(command, "r");
  if (pipe == NULL) { free(a); return 0; }
  size_t n = fread(got, 1, sizeof got - 1, pipe);
  got[n] = '\0';
  int status = pclose(pipe);
  int ok = status == 0 && strcmp(got, expected) == 0;
  if (!ok) fprintf(stderr, "FAIL emit %s: %s", name, got);
  free(a);
  return ok;
}

/* No op stops the call (S4 U3): a revert is a failure of each value row. */
static int execute(const char *name, Asm *a, const unsigned char *want) {
  char expected[68] = "0x";
  for (size_t i = 0; i < 32; i++) snprintf(expected + 2 + 2 * i, 3, "%02x", want[i]);
  strcpy(expected + 66, "\n");
  return run_evm(name, a, expected);
}

/* Expect a 36-byte Refusal(uint256) revert carrying CODE (Q-S4-9). */
static int execute_refusal(const char *name, Asm *a, uint32_t code) {
  char expected[128];
  snprintf(expected, sizeof expected, "0x%08x%056x%08x\n error: execution reverted\n",
           REFUSAL_SELECTOR, 0u, code);
  return run_evm(name, a, expected);
}

/* The word on the stack goes to memory 0 and is the result (32 bytes); the
   refuse label ends in the shared Refusal(uint256) REVERT block (Q-S4-9). */
static int finish(const char *name, Asm *a, const Emit *e, const unsigned char *want) {
  emit_store(a, 0);
  asm_push(a, 32);
  asm_op(a, EVM_OP_PUSH0);
  asm_op(a, EVM_OP_RETURN);
  asm_jumpdest(a, e->refuse);
  emit_refusal(a);
  return execute(name, a, want);
}

/* Execute IR_STMT_REFUSE with CODE and assert exact 36-byte Refusal(uint256) data. */
static int refuse_stmt(const char *name, uint32_t code) {
  Asm *a = calloc(1, sizeof *a);
  if (a == NULL) return 0;
  Emit e = {a, 32, asm_label(a), EVM_BUILD_IR};
  const IrStmt stmt = {.kind = IR_STMT_REFUSE, .code = code};
  if (!emit_stmt(&e, &stmt)) { free(a); return 0; }
  asm_jumpdest(a, e.refuse);
  emit_refusal(a);
  return execute_refusal(name, a, code);
}

/* Exercise emit_refuse_if: COND != 0 reverts with CODE; COND == 0 pops CODE
   and leaves the value beneath COND intact. */
static int refuse_if_row(const char *name, uint64_t cond, IrRefusal code, uint64_t fallthrough) {
  Asm *a = calloc(1, sizeof *a);
  if (a == NULL) return 0;
  Emit e = {a, 32, asm_label(a), EVM_BUILD_IR};
  asm_push(a, fallthrough);
  asm_push(a, cond);
  emit_refuse_if(&e, code);
  if (cond != 0) {
    asm_jumpdest(a, e.refuse);
    emit_refusal(a);
    return execute_refusal(name, a, (uint32_t)code);
  }
  unsigned char word[32] = {0};
  for (size_t i = 0; i < 8; i++) word[31 - i] = (unsigned char)(fallthrough >> (8 * i));
  return finish(name, a, &e, word);
}

static int expression(const char *name, const IrExpr *expr, const unsigned char *want, const unsigned char *slot,
                      int write) {
  Asm *a = calloc(1, sizeof *a);
  if (a == NULL) return 0;
  Emit e = {a, 32, asm_label(a), EVM_BUILD_IR};
  if (slot != NULL && !write) {
    asm_push(a, 99);
    asm_push_word(a, slot);
    asm_op(a, EVM_OP_SSTORE);
  }
  int ok;
  if (write) {
    const IrExpr value = {.kind = IR_EXPR_CONST, .value = 99};
    const IrStmt store = {.kind = IR_STMT_SSTORE, .expr = expr, .value = &value};
    ok = emit_stmt(&e, &store);
    asm_push_word(a, slot);
    asm_op(a, EVM_OP_SLOAD);
  } else {
    ok = emit_expr(&e, expr);
  }
  if (!ok) { free(a); return 0; }
  return finish(name, a, &e, want);
}

/* local 1 := 0; REPEAT COUNT { local 1 := local 1 + 3 } (counter local 2,
   exact WORD_ADD sum); the result is local 1. */
static int repeat(const char *name, uint64_t count, uint64_t want) {
  Asm *a = calloc(1, sizeof *a);
  if (a == NULL) return 0;
  Emit e = {a, 32, asm_label(a), EVM_BUILD_IR};
  const IrExpr zero = {.kind = IR_EXPR_CONST, .value = 0};
  const IrExpr three = {.kind = IR_EXPR_CONST, .value = 3};
  const IrExpr times = {.kind = IR_EXPR_CONST, .value = count};
  const IrExpr acc = {.kind = IR_EXPR_LOCAL, .local = 1};
  const IrExpr sum = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_ADD, .left = &acc, .right = &three};
  const IrStmt step = {.kind = IR_STMT_SET, .local = 1, .expr = &sum};
  const IrStmt *const items[] = {&step};
  const IrStmt start = {.kind = IR_STMT_SET, .local = 1, .expr = &zero};
  const IrStmt loop = {.kind = IR_STMT_REPEAT, .counter = 2, .expr = &times, .body = {items, 1}};
  unsigned char word[32] = {0};
  for (size_t i = 0; i < 8; i++) word[31 - i] = (unsigned char)(want >> (8 * i));
  if (!emit_stmt(&e, &start) || !emit_stmt(&e, &loop)) { free(a); return 0; }
  emit_load(a, 32);
  return finish(name, a, &e, word);
}

static int binary(const char *name, IrOp op, uint64_t left, uint64_t right, uint64_t want) {
  const IrExpr x = {.kind = IR_EXPR_CONST, .value = left};
  const IrExpr y = {.kind = IR_EXPR_CONST, .value = right};
  const IrExpr expr = {.kind = IR_EXPR_BINARY, .op = op, .left = &x, .right = &y};
  unsigned char word[32] = {0};
  for (size_t i = 0; i < 8; i++) word[31 - i] = (unsigned char)(want >> (8 * i));
  return expression(name, &expr, word, NULL, 0);
}

int main(void) {
  if (system("command -v evm >/dev/null 2>&1") != 0) {
    puts("emit: skipped (evm not on PATH)");
    return 0;
  }
  int ok = 1;
  unsigned char input[64] = {0}, slot[32], value[32] = {0};
  input[31] = 7;
  input[63] = 4;
  value[31] = 99;
  keccak256(input, sizeof input, slot);
  const IrExpr key = {.kind = IR_EXPR_CONST, .value = 7};
  const IrExpr field = {.kind = IR_EXPR_CONST, .value = 4};
  const IrExpr hash = {.kind = IR_EXPR_BINARY, .op = IR_OP_KECCAK, .left = &key, .right = &field};
  const IrExpr load = {.kind = IR_EXPR_SLOAD, .left = &hash};
  ok &= expression("map-key-slot-hash", &hash, slot, NULL, 0);
  ok &= expression("map-read-initialized-slot", &load, value, slot, 0);
  ok &= expression("map-write-layout", &hash, value, slot, 1);
  ok &= binary("sub", IR_OP_SUB, 9, 4, 5);
  ok &= binary("sub-saturates", IR_OP_SUB, 4, 9, 0);
  ok &= binary("min-left", IR_OP_MIN, 4, 9, 4);
  ok &= binary("min-right", IR_OP_MIN, 9, 4, 4);
  ok &= binary("div", IR_OP_DIV, 9, 4, 2);
  ok &= binary("div-exact", IR_OP_DIV, 36, 4, 9);
  ok &= binary("div-zero-total", IR_OP_DIV, 9, 0, 0);
  ok &= binary("mod", IR_OP_MOD, 9, 4, 1);
  ok &= binary("mod-exact", IR_OP_MOD, 36, 4, 0);
  ok &= binary("mod-zero-total", IR_OP_MOD, 9, 0, 0);
  ok &= binary("word-add", IR_OP_WORD_ADD, 9, 4, 13);
  ok &= binary("word-add-limit", IR_OP_WORD_ADD, UINT64_MAX, 0, UINT64_MAX);
  ok &= binary("word-mul", IR_OP_WORD_MUL, 9, 4, 36);
  ok &= binary("word-mul-zero", IR_OP_WORD_MUL, 0, 4, 0);
  ok &= binary("le-true", IR_OP_LE, 4, 9, 1);
  ok &= binary("le-false", IR_OP_LE, 9, 4, 0);
  ok &= binary("lt-equal", IR_OP_LT, 4, 4, 0);
  ok &= binary("add-carry-clear", IR_OP_ADD_CARRY, 2, 3, 0);
  ok &= binary("add-carry-limit", IR_OP_ADD_CARRY, UINT64_MAX, 0, 0);
  ok &= binary("add-carry-set", IR_OP_ADD_CARRY, UINT64_MAX, 1, 1);
  ok &= binary("add-carry-equal-operands", IR_OP_ADD_CARRY, 9223372036854775808u, 9223372036854775808u, 1);
  ok &= binary("mul-carry-clear", IR_OP_MUL_CARRY, 6, 7, 0);
  ok &= binary("mul-carry-zero", IR_OP_MUL_CARRY, 0, UINT64_MAX, 0);
  ok &= binary("mul-carry-limit", IR_OP_MUL_CARRY, 4294967295u, 4294967297u, 0);
  ok &= binary("mul-carry-set", IR_OP_MUL_CARRY, 4294967296u, 4294967296u, 1);
  unsigned char max[32], zero[32] = {0}, carry[32] = {0}, square[32] = {0}, nested_input[64], nested_hash[32];
  memset(max, 255, sizeof max);
  carry[23] = 1;               /* 2^64 */
  memset(square + 16, 255, 7); /* (2^64 - 1)^2 = 2^128 - 2^65 + 1 */
  square[23] = 254;
  square[31] = 1;
  const IrExpr full = {.kind = IR_EXPR_WORD, .word = max};
  const IrExpr one = {.kind = IR_EXPR_CONST, .value = 1};
  const IrExpr limit = {.kind = IR_EXPR_CONST, .value = UINT64_MAX};
  const IrExpr empty = {.kind = IR_EXPR_CONST, .value = 0};
  const IrExpr add_wrap = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_ADD, .left = &full, .right = &one};
  const IrExpr add_ok = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_ADD, .left = &full, .right = &empty};
  const IrExpr add_carry = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_ADD, .left = &limit, .right = &one};
  const IrExpr mul_full = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_MUL, .left = &full, .right = &one};
  const IrExpr mul_square = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_MUL, .left = &limit, .right = &limit};
  const IrExpr mul_zero = {.kind = IR_EXPR_BINARY, .op = IR_OP_WORD_MUL, .left = &full, .right = &empty};
  const IrExpr nested = {.kind = IR_EXPR_BINARY, .op = IR_OP_KECCAK, .left = &hash, .right = &field};
  memcpy(nested_input, slot, 32);
  memcpy(nested_input + 32, input + 32, 32);
  keccak256(nested_input, sizeof nested_input, nested_hash);
  ok &= expression("u256-add-wraps", &add_wrap, zero, NULL, 0);
  ok &= expression("u256-add-limit", &add_ok, max, NULL, 0);
  ok &= expression("word-add-past-2^64", &add_carry, carry, NULL, 0);
  ok &= expression("u256-mul-full", &mul_full, max, NULL, 0);
  ok &= expression("word-mul-past-2^64", &mul_square, square, NULL, 0);
  ok &= expression("u256-mul-right-zero", &mul_zero, zero, NULL, 0);
  ok &= expression("nested-map-hash", &nested, nested_hash, NULL, 0);
  ok &= repeat("repeat-five", 5, 15);
  ok &= repeat("repeat-zero", 0, 0);
  ok &= refuse_stmt("refuse-bad-calldata", IR_REFUSAL_BAD_CALLDATA);
  ok &= refuse_stmt("refuse-token-call", IR_REFUSAL_TOKEN_CALL);
  ok &= refuse_stmt("refuse-none", IR_REFUSAL_NONE);
  ok &= refuse_stmt("refuse-guest-0", 16u);
  ok &= refuse_if_row("refuse-if-taken", 1, IR_REFUSAL_DIRTY_ARG, 77);
  ok &= refuse_if_row("refuse-if-clear", 0, IR_REFUSAL_DIRTY_ARG, 77);
  if (ok) printf("emit: %u execution regressions passed\n", executions);
  else puts("emit: failures");
  return !ok;
}
