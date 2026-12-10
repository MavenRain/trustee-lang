/* The first-order IR between the front end and a target. SHARED by the tcc
   kits.

   The IR word is the word of the target: Wasm 64 bits, EVM 256 bits (in
   this kit, the EVM word). IrScalar keeps the range of each value: a Nat is
   below 2^64, a Flag is 0 or 1, an Addr is below 2^160. Locals are
   numbered from 0. The parameters of an entry are locals 0 to
   param_count - 1. A heap block is a run of words. A target resets its bump
   allocator at each call.

   Exact ops (S4 U3, S1-1): no op stops the call. WORD_ADD and WORD_MUL are
   the EVM ADD and MUL. The erased Fits proof of natAdd, natMul, u256Add and
   u256Mul shows that the result is in range. DIV and MOD get a NonZero
   divisor by type, and EVM DIV and MOD are total. The Wasm lowering of the
   H3 ruling uses the lazy ops ADD_CARRY and MUL_CARRY. */
#ifndef LANG_IR_H
#define LANG_IR_H

#include <stddef.h>
#include <stdint.h>

/* The ABI type of a parameter or a result. U256 and ADDR are for the EVM
   kit only (slice K4b): there a word is 32 bytes. */
typedef enum {
  IR_SCALAR_NAT,     /* uint64 */
  IR_SCALAR_FLAG,    /* bool */
  IR_SCALAR_U256,    /* uint256 */
  IR_SCALAR_ADDR,    /* address */
  IR_SCALAR_BYTES32  /* bytes32 */
} IrScalar;

typedef enum {
  IR_OP_ADD,       /* the sum modulo 2^64 */
  IR_OP_SUB,       /* truncates at 0 */
  IR_OP_MUL,       /* the product modulo 2^64 */
  IR_OP_EQ,        /* 1 when equal, else 0 */
  IR_OP_LE,        /* 1 when left <= right, else 0 */
  IR_OP_ADD_CARRY, /* 1 when the sum is larger than 2^64 - 1, else 0 */
  IR_OP_MUL_CARRY, /* 1 when the product is larger than 2^64 - 1, else 0 */
  IR_OP_OR,        /* bitwise or (the lowering gives it flags only) */
  IR_OP_LT,        /* 1 when left < right, else 0 */
  IR_OP_DIV,       /* the floor of left / right; the divisor is a NonZero value (S1-9) */
  IR_OP_MIN,       /* the smaller operand */
  IR_OP_KECCAK,    /* keccak256(left . right), each a 32-byte word */
  IR_OP_WORD_ADD,  /* the sum modulo 2^256: EVM ADD (a Fits sum, a List index or slot) */
  IR_OP_MOD,       /* left modulo right; the divisor is a NonZero value (S1-9) */
  IR_OP_WORD_MUL   /* the product modulo 2^256: EVM MUL (a Fits product, S4 U3) */
} IrOp;

/* The call data that IR_EXPR_ENV reads (C-K4-12). */
typedef enum {
  IR_ENV_NOW,   /* the block time: EVM TIMESTAMP */
  IR_ENV_CALLER /* the sender: EVM CALLER */
} IrEnv;

typedef enum {
  IR_EXPR_CONST,  /* value */
  IR_EXPR_LOCAL,  /* local */
  IR_EXPR_BINARY, /* op left right */
  IR_EXPR_LOAD,   /* word number field of the block at address left */
  IR_EXPR_WORD,   /* the 32-byte big-endian word at word (a U256 or Addr constant) */
  IR_EXPR_ENV,    /* the IrEnv value field */
  IR_EXPR_SLOAD   /* the storage word at slot left (EVM SLOAD) */
} IrExprKind;

typedef struct IrExpr IrExpr;
struct IrExpr {
  IrExprKind kind;
  uint64_t value;
  uint32_t local;
  IrOp op;
  uint32_t field;
  const IrExpr *left;
  const IrExpr *right;
  const unsigned char *word;
};

typedef struct IrStmt IrStmt;

/* The boundary refusal codes (Q-S4-10): the uint256 argument of the
   Refusal(uint256) REVERT data (Q-S4-9). Codes 7 to 15 are reserved. Guest
   Refusal constructor i has code REFUSAL_CODE_BASE + i (src/front/contract.h). */
typedef enum {
  IR_REFUSAL_BAD_CALLDATA = 0,
  IR_REFUSAL_CALL_VALUE = 1,
  IR_REFUSAL_DIRTY_ARG = 2,
  IR_REFUSAL_UNKNOWN_SELECTOR = 3,
  IR_REFUSAL_TOKEN_CALL = 4,
  IR_REFUSAL_LIST_FULL = 5,
  IR_REFUSAL_NONE = 6
} IrRefusal;

/* Global execution caps (S4 U12, Q-S4-12, Q-S4-U12-1, Q-S4-U12-2). */
enum {
  LIST_MAX = 64,
  TOKEN_GAS_CAP = 100000
};

typedef struct {
  const IrStmt *const *items;
  size_t count;
} IrBlock;

typedef enum {
  IR_STMT_SET,    /* local := expr */
  IR_STMT_ALLOC,  /* local := address of a new block; word k := fields[k] */
  IR_STMT_IF,     /* expr != 0: body, else: otherwise */
  IR_STMT_REPEAT, /* counter := expr, then run body counter times */
  IR_STMT_WHILE,  /* counter := expr; run body while counter > 0 and local != 0,
                     counter decreasing by 1 at each run; body sets local */
  IR_STMT_RETURN, /* return expr */
  IR_STMT_SSTORE, /* storage word at slot expr := value (EVM SSTORE) */
  IR_STMT_REFUSE, /* stop the call, undo the stores: EVM REVERT with the
                     Refusal(uint256) data of code (Q-S4-9) */
  IR_STMT_STOP,   /* stop the call, keep the stores: EVM STOP */
  IR_STMT_LOG,    /* EVM LOG1 (C-K4-13): topic 0 = keccak256 of name(types),
                     data = the field_count words of fields */
  IR_STMT_CALL    /* EVM CALL to the token word expr (C-K4-14, C-K4d-6): the
                     selector of name(types), then the field_count words of fields */
} IrStmtKind;

struct IrStmt {
  IrStmtKind kind;
  uint32_t local;
  uint32_t counter;
  uint32_t code; /* IR_STMT_REFUSE: the refusal code (IrRefusal) */
  const IrExpr *expr;
  const IrExpr *value;
  const IrExpr *const *fields;
  size_t field_count;
  IrBlock body;
  IrBlock otherwise;
  const char *name;      /* IR_STMT_LOG: the event name; IR_STMT_CALL: the function name */
  const IrScalar *types; /* IR_STMT_LOG and IR_STMT_CALL: the type of each field */
};

/* One exported entry. The body block ends in RETURN, REVERT or STOP on
   each path. An EVM entry has no result: STOP ends it. */
typedef struct {
  const char *name;
  const IrScalar *params;
  size_t param_count;
  IrScalar result;
  uint32_t local_count; /* includes the parameters */
  IrBlock body;
} IrFunc;

typedef struct {
  const IrFunc *funcs;
  size_t func_count;
} IrProgram;

#endif
