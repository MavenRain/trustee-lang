/* The Wasm 1.0 MVP opcodes and section ids of the writer (src/wasm.c) and
   test/notraptool.c (S5 U3). Ported from notary-lang (1bcab14). An entry
   X(NAME, BYTE, IMM) gives the opcode name, its byte and the kind of its
   immediate. The list holds only trap-free MVP opcodes plus i64.div_u and
   i64.rem_u (which notraptool accepts only after the 5-op divisor guard).
   It has no unreachable, no call_indirect, no memory.grow and no floats. */
#ifndef LANG_WASMOP_H
#define LANG_WASMOP_H

/* The Wasm 1.0 binary section ids. */
typedef enum {
  WASM_SEC_CUSTOM = 0,
  WASM_SEC_TYPE = 1,
  WASM_SEC_IMPORT = 2,
  WASM_SEC_FUNCTION = 3,
  WASM_SEC_TABLE = 4,
  WASM_SEC_MEMORY = 5,
  WASM_SEC_GLOBAL = 6,
  WASM_SEC_EXPORT = 7,
  WASM_SEC_START = 8,
  WASM_SEC_ELEMENT = 9,
  WASM_SEC_CODE = 10,
  WASM_SEC_DATA = 11
} WasmSection;

/* The Wasm 1.0 value type, limits and import/export kind bytes. */
enum {
  WASM_TYPE_FUNC = 0x60,
  WASM_TYPE_VOID = 0x40,
  WASM_TYPE_I32 = 0x7F,
  WASM_TYPE_I64 = 0x7E,
  WASM_TYPE_F32 = 0x7D,
  WASM_TYPE_F64 = 0x7C,
  WASM_LIMIT_MIN = 0x00,
  WASM_LIMIT_MIN_MAX = 0x01,
  WASM_KIND_FUNC = 0x00,
  WASM_KIND_TABLE = 0x01,
  WASM_KIND_MEMORY = 0x02,
  WASM_KIND_GLOBAL = 0x03
};

/* The kind of the immediate after an opcode (LEB128 is the integer encoding
   of the Wasm binary format). */
typedef enum {
  WASM_IMM_NONE,      /* no immediate */
  WASM_IMM_BLOCKTYPE, /* one block type byte */
  WASM_IMM_LABEL,     /* one label index, an unsigned LEB128 */
  WASM_IMM_LABELS,    /* a count N, N label indexes, then the default label */
  WASM_IMM_INDEX,     /* one function, local or global index */
  WASM_IMM_MEMARG,    /* the alignment, then the offset */
  WASM_IMM_I32,       /* one signed LEB128 of 32 bits */
  WASM_IMM_I64        /* one signed LEB128 of 64 bits */
} WasmImm;

#define WASM_OPS(X)                           \
  X(OP_BLOCK, 0x02, WASM_IMM_BLOCKTYPE)       \
  X(OP_LOOP, 0x03, WASM_IMM_BLOCKTYPE)        \
  X(OP_IF, 0x04, WASM_IMM_BLOCKTYPE)          \
  X(OP_ELSE, 0x05, WASM_IMM_NONE)             \
  X(OP_END, 0x0B, WASM_IMM_NONE)              \
  X(OP_BR, 0x0C, WASM_IMM_LABEL)              \
  X(OP_BR_IF, 0x0D, WASM_IMM_LABEL)           \
  X(OP_BR_TABLE, 0x0E, WASM_IMM_LABELS)       \
  X(OP_RETURN, 0x0F, WASM_IMM_NONE)           \
  X(OP_CALL, 0x10, WASM_IMM_INDEX)            \
  X(OP_DROP, 0x1A, WASM_IMM_NONE)             \
  X(OP_SELECT, 0x1B, WASM_IMM_NONE)           \
  X(OP_LOCAL_GET, 0x20, WASM_IMM_INDEX)       \
  X(OP_LOCAL_SET, 0x21, WASM_IMM_INDEX)       \
  X(OP_LOCAL_TEE, 0x22, WASM_IMM_INDEX)       \
  X(OP_GLOBAL_GET, 0x23, WASM_IMM_INDEX)      \
  X(OP_GLOBAL_SET, 0x24, WASM_IMM_INDEX)      \
  X(OP_I32_LOAD, 0x28, WASM_IMM_MEMARG)       \
  X(OP_I64_LOAD, 0x29, WASM_IMM_MEMARG)       \
  X(OP_I32_LOAD8_U, 0x2D, WASM_IMM_MEMARG)    \
  X(OP_I64_LOAD8_U, 0x31, WASM_IMM_MEMARG)    \
  X(OP_I32_STORE, 0x36, WASM_IMM_MEMARG)      \
  X(OP_I64_STORE, 0x37, WASM_IMM_MEMARG)      \
  X(OP_I32_STORE8, 0x3A, WASM_IMM_MEMARG)     \
  X(OP_I64_STORE8, 0x3C, WASM_IMM_MEMARG)     \
  X(OP_I32_CONST, 0x41, WASM_IMM_I32)         \
  X(OP_I64_CONST, 0x42, WASM_IMM_I64)         \
  X(OP_I32_EQZ, 0x45, WASM_IMM_NONE)          \
  X(OP_I32_EQ, 0x46, WASM_IMM_NONE)           \
  X(OP_I32_NE, 0x47, WASM_IMM_NONE)           \
  X(OP_I32_LT_U, 0x49, WASM_IMM_NONE)         \
  X(OP_I32_GT_U, 0x4B, WASM_IMM_NONE)         \
  X(OP_I32_LE_U, 0x4D, WASM_IMM_NONE)         \
  X(OP_I32_GE_U, 0x4F, WASM_IMM_NONE)         \
  X(OP_I64_EQZ, 0x50, WASM_IMM_NONE)          \
  X(OP_I64_EQ, 0x51, WASM_IMM_NONE)           \
  X(OP_I64_NE, 0x52, WASM_IMM_NONE)           \
  X(OP_I64_LT_U, 0x54, WASM_IMM_NONE)         \
  X(OP_I64_GT_U, 0x56, WASM_IMM_NONE)         \
  X(OP_I64_LE_U, 0x58, WASM_IMM_NONE)         \
  X(OP_I64_GE_U, 0x5A, WASM_IMM_NONE)         \
  X(OP_I32_ADD, 0x6A, WASM_IMM_NONE)          \
  X(OP_I32_SUB, 0x6B, WASM_IMM_NONE)          \
  X(OP_I32_MUL, 0x6C, WASM_IMM_NONE)          \
  X(OP_I32_AND, 0x71, WASM_IMM_NONE)          \
  X(OP_I32_OR, 0x72, WASM_IMM_NONE)           \
  X(OP_I32_XOR, 0x73, WASM_IMM_NONE)          \
  X(OP_I32_SHL, 0x74, WASM_IMM_NONE)          \
  X(OP_I32_SHR_U, 0x76, WASM_IMM_NONE)        \
  X(OP_I64_ADD, 0x7C, WASM_IMM_NONE)          \
  X(OP_I64_SUB, 0x7D, WASM_IMM_NONE)          \
  X(OP_I64_MUL, 0x7E, WASM_IMM_NONE)          \
  X(OP_I64_DIV_U, 0x80, WASM_IMM_NONE)        \
  X(OP_I64_REM_U, 0x82, WASM_IMM_NONE)        \
  X(OP_I64_AND, 0x83, WASM_IMM_NONE)          \
  X(OP_I64_OR, 0x84, WASM_IMM_NONE)           \
  X(OP_I64_XOR, 0x85, WASM_IMM_NONE)          \
  X(OP_I64_SHL, 0x86, WASM_IMM_NONE)          \
  X(OP_I64_SHR_U, 0x88, WASM_IMM_NONE)        \
  X(OP_I64_ROTL, 0x89, WASM_IMM_NONE)         \
  X(OP_I32_WRAP_I64, 0xA7, WASM_IMM_NONE)     \
  X(OP_I64_EXTEND_I32_U, 0xAD, WASM_IMM_NONE)

#endif
