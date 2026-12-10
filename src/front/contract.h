/* The contract prelude (slice K3a): Env, Out, and the closed Refusal family (S4 U2, R-1). */
#ifndef LANG_FRONT_CONTRACT_H
#define LANG_FRONT_CONTRACT_H

#include <stddef.h>
#include <stdint.h>

#define CONTRACT_SOURCE_NAME "contract prelude"
#define REFUSAL_CODE_BASE 16u

extern const char contract_source[];
extern const size_t contract_source_len;

/* Single C table of guest Refusal constructors (R-1, Q-S4-10).
   Constructor i has boundary code REFUSAL_CODE_BASE + i (16 + i).
   Later units append at the end only so existing codes never move. */
extern const char *const REFUSAL_NAMES[];
extern const uint32_t REFUSAL_COUNT;

/* Boundary code for constructor index INDEX (16 + INDEX), or 0 if out of range. */
uint32_t refusal_code(uint32_t index);
/* Constructor index for NAME in REFUSAL_NAMES, or REFUSAL_COUNT if not found. */
uint32_t refusal_index(const char *name);

#endif
