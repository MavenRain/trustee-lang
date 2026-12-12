/* The lowering of a checked program to EVM code (slice K4a). The file is
   apart from src/evm.c, because build/asmtool links src/evm.c without the
   front end. */
#ifndef LANG_LOWER_H
#define LANG_LOWER_H

#include <stdio.h>

#include "front/core.h"
#include "target.h"

/* The target of `langc build` (S5, Q-S5-2): one target for each call. */
typedef enum {
  BUILD_EVM,  /* --evm OUT, -o OUT, or no target flag: EVM code, hex */
  BUILD_WASM, /* --wasm OUT: a Wasm 1.0 module (S5 U4) */
  BUILD_ESM,  /* --esm OUT: an ECMAScript module (S5 U6) */
  BUILD_PLONKISH, /* --plonkish OUT: PLONKish JSON, BN254 Fr (S6b U6) */
  BUILD_AIR,      /* --air OUT: AIR JSON, Goldilocks (S6b U6) */
  BUILD_RISCV     /* --riscv OUT: a scalar RV64IM guest in ELF64 */
} BuildTarget;

/* One (slot, value) word pair of the start state, big-endian words. */
typedef struct {
  unsigned char slot[32], val[32];
} LowerPair;

/* The target-neutral lowering of a checked contract (S5 U2). PROG holds one
   function for each entry and view in source order; IS_VIEW[k] is 1 when
   function k is a view. PAIRS holds the PAIR_COUNT words of the start
   state. All of the memory is in the arena of the machine. */
typedef struct {
  IrProgram prog;
  const LowerPair *pairs;
  size_t pair_count;
  const int *is_view;
} LowerContract;

/* Lowers the checked program M into OUT once for all targets. Returns 0, or
   1 after a refusal (REFUSE_LOWER, OOM) with a diagnostic on M->diag. */
int lower_contract_into(Machine *m, LowerContract *out);

/* Writes PART of the TARGET code of the checked program M on OUT. The
   lowering runs first for each target. Returns 0, 1 after a refusal
   (REFUSE_LOWER, EVM_SIZE, OOM, or PLANNED for a target that is not built
   yet) or 2 after IO_WRITE; each failure writes a diagnostic on M->diag. */
int lower_build_target(Machine *m, BuildTarget target, TargetPart part, FILE *out);

/* Writes PART of the EVM contract code of the checked program M on OUT as
   one hex line: lower_build_target with BUILD_EVM. */
int lower_build(Machine *m, TargetPart part, FILE *out);

/* Writes the `langc abi` lines of the checked program M on OUT (C-K4-16):
   one for each entry and view in source order, then one for each event in
   declaration order. Each line is the selector (4 bytes, or the 32 bytes of
   topic 0 for an event), the signature and the kind. Returns 0, or 1 or 2
   as lower_build. */
int lower_abi(Machine *m, FILE *out, int json);

#endif
