/* Poseidon2 over BN254 Fr and the sponge of the codebase database (S3 U2,
 * D-2). Ported byte for byte from notary-lang 215253e src/db/poseidon2.c
 * (Grain LFSR from barter-lang; permutation from the HorizenLabs reference
 * plain_implementations/src/poseidon2/poseidon2.rs). The KAT row compares
 * permute(0, 1, 2) with the HorizenLabs vector. See db/poseidon2.h.
 * Only this header comment differs from the pinned snapshot. */
#include "db/poseidon2.h"

#include <string.h>

#define P2_GRAIN_BITS 80u
/* The bit length of r. */
#define P2_FIELD_BITS 254u
/* The bytes of one chunk of the input: 31 bytes are below r. */
#define P2_CHUNK 31u

/* The 80-bit LFSR in a ring: logical bit K is s[(head + K) % 80]. */
typedef struct {
  unsigned char s[P2_GRAIN_BITS];
  uint32_t head;
} P2Grain;

/* Shift once: the new bit is s62 ^ s51 ^ s38 ^ s23 ^ s13 ^ s0. */
static unsigned char p2_grain_step(P2Grain *g) {
  unsigned char b =
      (unsigned char)(g->s[(g->head + 62u) % P2_GRAIN_BITS] ^ g->s[(g->head + 51u) % P2_GRAIN_BITS] ^
                      g->s[(g->head + 38u) % P2_GRAIN_BITS] ^ g->s[(g->head + 23u) % P2_GRAIN_BITS] ^
                      g->s[(g->head + 13u) % P2_GRAIN_BITS] ^ g->s[g->head]);
  g->s[g->head] = b;
  g->head = (g->head + 1u) % P2_GRAIN_BITS;
  return b;
}

/* Put the WIDTH low bits of VALUE at bit AT, the most significant first. */
static uint32_t p2_put_bits(P2Grain *g, uint32_t at, uint32_t value, uint32_t width) {
  uint32_t i;
  for (i = 0; i < width; i++)
    g->s[at + i] = (unsigned char)((value >> (width - 1u - i)) & 1u);
  return at + width;
}

/* The seed: field 1 (a prime field), S-box 0 (x^alpha), n, t, R_F, R_P, the
 * rest 1; then 160 discarded steps. */
static void p2_grain_init(P2Grain *g) {
  uint32_t at = 0;
  uint32_t i;
  g->head = 0;
  at = p2_put_bits(g, at, 1u, 2u);
  at = p2_put_bits(g, at, 0u, 4u);
  at = p2_put_bits(g, at, P2_FIELD_BITS, 12u);
  at = p2_put_bits(g, at, P2_WIDTH, 12u);
  at = p2_put_bits(g, at, P2_RF, 10u);
  at = p2_put_bits(g, at, P2_RP, 10u);
  for (i = at; i < P2_GRAIN_BITS; i++)
    g->s[i] = 1u;
  for (i = 0; i < 160u; i++)
    (void)p2_grain_step(g);
}

/* One output bit: a pair (b, x) gives x when b is 1, and nothing when b is
 * 0. */
static unsigned char p2_grain_bit(P2Grain *g) {
  unsigned char b = p2_grain_step(g);
  while (b == 0u) {
    (void)p2_grain_step(g);
    b = p2_grain_step(g);
  }
  return p2_grain_step(g);
}

/* OUT = the next 254 output bits as a 32-byte big-endian number, the first
 * bit the most significant. */
static void p2_grain_be32(unsigned char out[32], P2Grain *g) {
  uint32_t i;
  uint32_t at;
  memset(out, 0, 32);
  for (i = 0; i < P2_FIELD_BITS; i++) {
    at = P2_FIELD_BITS - 1u - i;
    out[31u - at / 8u] = (unsigned char)(out[31u - at / 8u] | (p2_grain_bit(g) << (at % 8u)));
  }
}

/* OUT = the next constant: a draw, drawn again while it is r or more. */
static void p2_draw(Fe *out, P2Grain *g) {
  unsigned char v[32];
  p2_grain_be32(v, g);
  while (!fr_from_be32(out, v))
    p2_grain_be32(v, g);
}

/* The constants that round R draws: 1 (lane 0) for a partial round, else
 * 3. */
static uint32_t p2_lanes(uint32_t r) {
  return r >= P2_RF / 2u && r < P2_RF / 2u + P2_RP ? 1u : P2_WIDTH;
}

/* R_F t + R_P = 80 draws in round order, as the reference script draws them
 * (variant B of the S3 U2 design; the KAT row decides it). The lanes 1 and 2
 * of a partial round stay 0; p2_perm does not read them. */
void p2_params(P2Params *out) {
  P2Grain g;
  uint32_t r;
  uint32_t i;
  memset(out, 0, sizeof *out);
  p2_grain_init(&g);
  for (r = 0; r < P2_ROUNDS; r++)
    for (i = 0; i < p2_lanes(r); i++)
      p2_draw(&out->rc[r * P2_WIDTH + i], &g);
}

/* X = X^5. */
static void p2_sbox(Fe *x) {
  Fe sq;
  Fe quad;
  fr_mul(&sq, x, x);
  fr_mul(&quad, &sq, &sq);
  fr_mul(x, &quad, x);
}

/* circ(2, 1, 1): each lane adds the sum of the lanes. */
static void p2_external(Fe s[P2_WIDTH]) {
  Fe sum;
  fr_add(&sum, &s[0], &s[1]);
  fr_add(&sum, &sum, &s[2]);
  fr_add(&s[0], &s[0], &sum);
  fr_add(&s[1], &s[1], &sum);
  fr_add(&s[2], &s[2], &sum);
}

/* The rows [2, 1, 1], [1, 2, 1], [1, 1, 3]. */
static void p2_internal(Fe s[P2_WIDTH]) {
  Fe sum;
  fr_add(&sum, &s[0], &s[1]);
  fr_add(&sum, &sum, &s[2]);
  fr_add(&s[0], &s[0], &sum);
  fr_add(&s[1], &s[1], &sum);
  fr_add(&s[2], &s[2], &s[2]);
  fr_add(&s[2], &s[2], &sum);
}

/* A full round: add the 3 constants of the round, the S-box on each lane,
 * then the external matrix. */
static void p2_full(Fe s[P2_WIDTH], const Fe *rc) {
  uint32_t i;
  for (i = 0; i < P2_WIDTH; i++) {
    fr_add(&s[i], &s[i], &rc[i]);
    p2_sbox(&s[i]);
  }
  p2_external(s);
}

void p2_perm(Fe s[P2_WIDTH], const P2Params *p) {
  uint32_t r;
  p2_external(s);
  for (r = 0; r < P2_RF / 2u; r++)
    p2_full(s, &p->rc[r * P2_WIDTH]);
  for (r = P2_RF / 2u; r < P2_RF / 2u + P2_RP; r++) {
    fr_add(&s[0], &s[0], &p->rc[r * P2_WIDTH]);
    p2_sbox(&s[0]);
    p2_internal(s);
  }
  for (r = P2_RF / 2u + P2_RP; r < P2_ROUNDS; r++)
    p2_full(s, &p->rc[r * P2_WIDTH]);
}

/* OUT = element K of the input: 1 (the version), the byte count, then chunk
 * K - 2 (bytes 31 (K - 2) .. 31 (K - 2) + 30 as a 31-byte big-endian number;
 * the last chunk has zero bytes at the end; past the last chunk, 0). */
static void p2_element(Fe *out, size_t k, const unsigned char *bytes, size_t len) {
  unsigned char buf[32];
  size_t at;
  if (k == 0) {
    fr_from_u64(out, 1u);
    return;
  }
  if (k == 1u) {
    fr_from_u64(out, (uint64_t)len);
    return;
  }
  at = P2_CHUNK * (k - 2u);
  memset(buf, 0, sizeof buf);
  if (at < len)
    memcpy(buf + 1, bytes + at, len - at < P2_CHUNK ? len - at : P2_CHUNK);
  /* buf[0] is 0, so the value is below 2^248 < r. */
  (void)fr_from_be32(out, buf);
}

void p2_hash(unsigned char out[32], const P2Params *p, const unsigned char *bytes, size_t len) {
  Fe s[P2_WIDTH];
  Fe e;
  size_t count = 2u + (len + P2_CHUNK - 1u) / P2_CHUNK;
  size_t k;
  memset(s, 0, sizeof s);
  for (k = 0; k < count; k += 2u) {
    p2_element(&e, k, bytes, len);
    fr_add(&s[0], &s[0], &e);
    p2_element(&e, k + 1u, bytes, len);
    fr_add(&s[1], &s[1], &e);
    p2_perm(s, p);
  }
  fr_to_be32(out, &s[0]);
}
