/* The ES module back end of `langc build --esm OUT` (S5 U6, Q-S5-3,
   S5-DESIGN sec C). The module uses 256-bit BigInt words, usage-driven
   helpers, in-module Keccak-256, `initStorage`, `__init`, `__views`, and one
   export for each entry and view. Every output passes build/esmtool. */
#ifndef LANG_ESM_H
#define LANG_ESM_H
#include <stdio.h>
#include "lower.h"

/* Writes the standalone ES module of the lowered contract C on OUT. Returns
   0, 1 after REFUSE_LOWER (an IR shape or depth that the module cannot
   hold), or 2 after IO_WRITE; each failure writes a diagnostic on DIAG. */
int esm_build(const LowerContract *c, FILE *out, Diag *diag);

#endif
