/* Poseidon2 over BN254 Fr (S3 U2, D-2): width 3, R_F 8, R_P 56, the S-box
 * x^5, the external matrix circ(2, 1, 1) and the internal matrix
 * diag(1, 1, 2) + ones. Ported byte for byte from notary-lang 215253e
 * src/db/poseidon2.h. Round constants come from the Grain LFSR at run time
 * (p2_params); p2_hash is the sponge (rate 2, capacity 1). */
#ifndef NOTARY_DB_POSEIDON2_H
#define NOTARY_DB_POSEIDON2_H

#include <stddef.h>

#include "db/fr.h"

#define P2_WIDTH 3u
#define P2_RF 8u
#define P2_RP 56u
#define P2_ROUNDS (P2_RF + P2_RP)
#define P2_CONSTANTS (P2_ROUNDS * P2_WIDTH)

/* The round constants: rc[r * P2_WIDTH + i] for round r and lane i. A
 * partial round has a constant in lane 0 only (lanes 1 and 2 are 0). */
typedef struct {
  Fe rc[P2_CONSTANTS];
} P2Params;

void p2_params(P2Params *out);
/* The permutation of STATE, in place. */
void p2_perm(Fe state[P2_WIDTH], const P2Params *p);
/* OUT = the hash of the LEN bytes at BYTES, 32 bytes big-endian. */
void p2_hash(unsigned char out[32], const P2Params *p, const unsigned char *bytes, size_t len);

#endif
