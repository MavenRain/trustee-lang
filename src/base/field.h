/* Field arithmetic for BN254 Fr and Goldilocks (S4 U2d).
 * C99 and TinyCC safe: no 128-bit integer extensions. */
#ifndef LANG_BASE_FIELD_H
#define LANG_BASE_FIELD_H

#include <stddef.h>
#include <stdint.h>

#include "db/fr.h"

#define FG_MODULUS 0xffffffff00000001ULL /* 2^64 - 2^32 + 1 */
#define FG_EPSILON 0xffffffffULL         /* 2^32 - 1 */

/* BN254 Fr extensions over src/db/fr.c (Fe, fr_from_be32, fr_to_be32,
 * fr_from_u64, fr_add, fr_mul). */
int fr_is_zero(const Fe *a);
int fr_eq(const Fe *a, const Fe *b);
void fr_sub(Fe *out, const Fe *a, const Fe *b);
void fr_neg(Fe *out, const Fe *a);
/* Returns 1 and writes a^(r-2) mod r; returns 0 (out untouched) if a == 0. */
int fr_inv(Fe *out, const Fe *a);
/* Parses lowercase hex digits (without "0x"). Returns 1 if canonical < r, else 0. */
int fr_from_hex(Fe *out, const char *hex, size_t len);
void fr_to_hex(char out[67], const Fe *x);
void fr_to_u64x4(uint64_t out[4], const Fe *x);
int fr_from_u64x4(Fe *out, const uint64_t in[4]);

/* Goldilocks field F_p, p = 2^64 - 2^32 + 1 (all inputs/outputs canonical < p). */
uint64_t fg_from_u64(uint64_t x);
uint64_t fg_add(uint64_t a, uint64_t b);
uint64_t fg_sub(uint64_t a, uint64_t b);
uint64_t fg_neg(uint64_t a);
uint64_t fg_mul(uint64_t a, uint64_t b);
int fg_inv(uint64_t *out, uint64_t a);
int fg_eq(uint64_t a, uint64_t b);
int fg_is_zero(uint64_t a);
int fg_from_be8(uint64_t *out, const unsigned char in[8]);
void fg_to_be8(unsigned char out[8], uint64_t x);
int fg_from_hex(uint64_t *out, const char *hex, size_t len);
void fg_to_hex(char out[19], uint64_t x);

#endif
