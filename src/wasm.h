/* The Wasm 1.0 back end of `langc build --wasm OUT` (S5 U4, Q-S5-3,
   Q-S5-4). The module has a fixed memory, 6 "env" imports, acyclic 256-bit
   word helpers, `__init` and one export for each entry and view. Every op is
   in src/wasmop.h, so build/notraptool accepts the module. */
#ifndef LANG_WASM_H
#define LANG_WASM_H
#include <stdio.h>
#include "lower.h"

/* Writes the Wasm module of the lowered contract C on OUT. Returns 0, 1
   after REFUSE_LOWER (an IR shape or a size that the module cannot hold),
   or 2 after IO_WRITE; each failure writes a diagnostic on DIAG. */
int wasm_build(const LowerContract *c, FILE *out, Diag *diag);

#endif
