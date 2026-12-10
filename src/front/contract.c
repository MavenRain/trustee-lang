/* The contract prelude (slice K3a) and Refusal table (S4 U2, R-1).
   front_load reads contract_source after domain/domain.lang, and check_program
   registers Refusal from REFUSAL_NAMES directly (VIS_GUEST). */
#include <string.h>

#include "front/contract.h"

const char contract_source[] =
  "family Env := makeEnv (now : Nat) (caller : Addr)\n"
  "family Out := pay (payToken : Addr) (payTo : Addr) (payAmount : U256)\n"
  "  | pull (pullToken : Addr) (pullFrom : Addr) (pullTo : Addr) (pullAmount : U256)\n"
  "  | emit (emitTag : Nat) (emitFields : List U256)\n";

const size_t contract_source_len = sizeof contract_source - 1u;

/* Initial Refusal constructors from SPEC.md sections 5 and 6 (S4 U2, R-1).
   Append at the end only so constructor code 16 + i never moves. */
const char *const REFUSAL_NAMES[] = {
  "refuseSegment",
  "refuseZeroDen",
  "refuseWindow",
  "refuseBps",
  "refuseVerdict",
  "refuseActor",
  "refuseEngagement",
  "refuseOverflow",
  "refuseClose",
  "refuseAmend"
};

const uint32_t REFUSAL_COUNT = (uint32_t)(sizeof REFUSAL_NAMES / sizeof REFUSAL_NAMES[0]);

uint32_t refusal_code(uint32_t index) {
  return index < REFUSAL_COUNT ? REFUSAL_CODE_BASE + index : 0u;
}

uint32_t refusal_index(const char *name) {
  uint32_t i;
  if (name == NULL)
    return REFUSAL_COUNT;
  for (i = 0; i < REFUSAL_COUNT; i++) {
    if (strcmp(REFUSAL_NAMES[i], name) == 0)
      return i;
  }
  return REFUSAL_COUNT;
}
