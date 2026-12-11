/* Field module checks (S6 U2) for src/base/field.c: the BN254 Fr extensions
 * and the Goldilocks field. Prints "fieldtool: N checked" and returns 0 when
 * all checks pass. Prints one "FAIL ..." line for each bad check and returns 1. */
#include <stdio.h>
#include <string.h>

#include "base/field.h"

#define R_HEX "30644e72e131a029b85045b68181585d2833e84879b9709143e1f593f0000001"
#define RM1_HEX "30644e72e131a029b85045b68181585d2833e84879b9709143e1f593f0000000"

typedef struct {
  unsigned checked;
  unsigned failed;
} Tally;

static void expect(Tally *t, int ok, const char *what) {
  t->checked++;
  if (!ok) {
    t->failed++;
    printf("FAIL %s\n", what);
  }
}

/* 1 when fr_inv gives a value V with A * V == 1. */
static int fr_inv_ok(const Fe *a) {
  Fe inv, prod, one;
  fr_from_u64(&one, 1u);
  if (!fr_inv(&inv, a))
    return 0;
  fr_mul(&prod, a, &inv);
  return fr_eq(&prod, &one);
}

static void check_fr(Tally *t) {
  static const uint64_t rm1[4] = {0x43e1f593f0000000ULL, 0x2833e84879b97091ULL,
                                  0xb85045b68181585dULL, 0x30644e72e131a029ULL};
  static const uint64_t r[4] = {0x43e1f593f0000001ULL, 0x2833e84879b97091ULL,
                                0xb85045b68181585dULL, 0x30644e72e131a029ULL};
  static const uint64_t ones[4] = {~0ULL, ~0ULL, ~0ULL, ~0ULL};
  Fe zero, one, seven, m1, x;
  uint64_t q[4];
  char hex[67];
  fr_from_u64(&zero, 0u);
  fr_from_u64(&one, 1u);
  fr_from_u64(&seven, 7u);
  m1 = zero;
  x = zero;
  expect(t, fr_from_hex(&m1, RM1_HEX, 64u), "fr_from_hex r-1");
  expect(t, !fr_from_hex(&x, R_HEX, 64u), "fr_from_hex r");
  expect(t, !fr_from_hex(&x, "1" RM1_HEX, 65u), "fr_from_hex 65 digits");
  expect(t, !fr_from_hex(&x, "", 0u) && !fr_from_hex(&x, "g", 1u), "fr_from_hex bad text");
  expect(t, fr_from_hex(&x, "0007", 4u) && fr_eq(&x, &seven), "fr_from_hex zero pad");
  fr_to_hex(hex, &m1);
  expect(t, strcmp(hex, "0x" RM1_HEX) == 0, "fr_to_hex r-1");
  fr_to_hex(hex, &zero);
  expect(t, strcmp(hex, "0x0") == 0, "fr_to_hex 0");
  fr_to_hex(hex, &seven);
  expect(t, strcmp(hex, "0x7") == 0, "fr_to_hex 7");
  expect(t, fr_is_zero(&zero) && !fr_is_zero(&one) && !fr_is_zero(&m1), "fr_is_zero");
  expect(t, fr_eq(&seven, &seven) && !fr_eq(&seven, &one) && !fr_eq(&m1, &zero), "fr_eq");
  fr_sub(&x, &zero, &one);
  expect(t, fr_eq(&x, &m1), "fr_sub 0 - 1");
  fr_sub(&x, &seven, &seven);
  expect(t, fr_is_zero(&x), "fr_sub 7 - 7");
  fr_sub(&x, &m1, &one);
  fr_add(&x, &x, &one);
  expect(t, fr_eq(&x, &m1), "fr_sub then fr_add");
  fr_neg(&x, &one);
  expect(t, fr_eq(&x, &m1), "fr_neg 1");
  fr_neg(&x, &zero);
  expect(t, fr_is_zero(&x), "fr_neg 0");
  fr_neg(&x, &m1);
  expect(t, fr_eq(&x, &one), "fr_neg r-1");
  expect(t, fr_inv_ok(&one) && fr_inv_ok(&seven) && fr_inv_ok(&m1), "fr_inv 1, 7, r-1");
  x = seven;
  expect(t, !fr_inv(&x, &zero) && fr_eq(&x, &seven), "fr_inv 0");
  fr_to_u64x4(q, &m1);
  expect(t, memcmp(q, rm1, sizeof q) == 0, "fr_to_u64x4 r-1");
  expect(t, fr_from_u64x4(&x, rm1) && fr_eq(&x, &m1), "fr_from_u64x4 r-1");
  x = seven;
  expect(t, !fr_from_u64x4(&x, r) && fr_eq(&x, &seven), "fr_from_u64x4 r");
  expect(t, !fr_from_u64x4(&x, ones), "fr_from_u64x4 2^256-1");
}

static void check_fg(Tally *t) {
  static const unsigned char be_m1[8] = {0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0};
  static const unsigned char be_p[8] = {0xff, 0xff, 0xff, 0xff, 0, 0, 0, 1};
  const uint64_t m1 = FG_MODULUS - 1u;
  const uint64_t two32 = 0x100000000ULL;
  const uint64_t two48 = 0x1000000000000ULL;
  unsigned char be[8];
  char hex[19];
  uint64_t v = 0;
  expect(t, fg_from_u64(0u) == 0u && fg_from_u64(1u) == 1u && fg_from_u64(m1) == m1,
         "fg_from_u64 canonical");
  expect(t, fg_from_u64(FG_MODULUS) == 0u && fg_from_u64(~0ULL) == 0xfffffffeULL,
         "fg_from_u64 p and 2^64-1");
  expect(t, fg_add(m1, 1u) == 0u && fg_add(m1, m1) == 0xfffffffeffffffffULL, "fg_add wrap");
  expect(t, fg_add(two32, 1u) == 0x100000001ULL && fg_add(0u, 0u) == 0u, "fg_add plain");
  expect(t, fg_sub(0u, 1u) == m1 && fg_sub(m1, m1) == 0u, "fg_sub");
  expect(t, fg_sub(1u, two32) == 0xfffffffe00000002ULL, "fg_sub 1 - 2^32");
  expect(t, fg_neg(0u) == 0u && fg_neg(1u) == m1 && fg_neg(m1) == 1u, "fg_neg");
  expect(t, fg_mul(0u, m1) == 0u && fg_mul(1u, m1) == m1, "fg_mul 0 and 1");
  expect(t, fg_mul(two32, two32) == FG_EPSILON, "fg_mul 2^32 * 2^32");
  expect(t, fg_mul(two48, two48) == m1, "fg_mul 2^48 * 2^48");
  expect(t, fg_mul(m1, m1) == 1u, "fg_mul (p-1) * (p-1)");
  expect(t, fg_mul(m1, 2u) == 0xfffffffeffffffffULL, "fg_mul (p-1) * 2");
  expect(t, fg_mul(two32, m1) == 0xfffffffe00000001ULL, "fg_mul 2^32 * (p-1)");
  expect(t, !fg_inv(&v, 0u), "fg_inv 0");
  expect(t, fg_inv(&v, 1u) && v == 1u, "fg_inv 1");
  expect(t, fg_inv(&v, 7u) && fg_mul(7u, v) == 1u, "fg_inv 7");
  expect(t, fg_inv(&v, two32) && fg_mul(two32, v) == 1u, "fg_inv 2^32");
  expect(t, fg_inv(&v, m1) && v == m1, "fg_inv p-1");
  expect(t, fg_eq(m1, m1) && !fg_eq(1u, 2u), "fg_eq");
  expect(t, fg_is_zero(0u) && !fg_is_zero(1u) && !fg_is_zero(m1), "fg_is_zero");
  expect(t, fg_from_be8(&v, be_m1) && v == m1, "fg_from_be8 p-1");
  v = 7u;
  expect(t, !fg_from_be8(&v, be_p) && v == 7u, "fg_from_be8 p");
  fg_to_be8(be, m1);
  expect(t, memcmp(be, be_m1, sizeof be) == 0, "fg_to_be8 p-1");
  expect(t, fg_from_hex(&v, "ffffffff00000000", 16u) && v == m1, "fg_from_hex p-1");
  expect(t, !fg_from_hex(&v, "ffffffff00000001", 16u), "fg_from_hex p");
  expect(t, !fg_from_hex(&v, "ffffffffffffffff", 16u), "fg_from_hex 2^64-1");
  expect(t, !fg_from_hex(&v, "10000000000000000", 17u), "fg_from_hex 2^64");
  expect(t, fg_from_hex(&v, "100000000", 9u) && v == two32, "fg_from_hex 2^32");
  expect(t, fg_from_hex(&v, "0", 1u) && v == 0u, "fg_from_hex 0");
  expect(t, fg_from_hex(&v, "00000000000000001", 17u) && v == 1u, "fg_from_hex zero pad");
  expect(t, !fg_from_hex(&v, "", 0u) && !fg_from_hex(&v, "g", 1u), "fg_from_hex bad text");
  fg_to_hex(hex, m1);
  expect(t, strcmp(hex, "0xffffffff00000000") == 0, "fg_to_hex p-1");
  fg_to_hex(hex, 0u);
  expect(t, strcmp(hex, "0x0") == 0, "fg_to_hex 0");
}

int main(void) {
  Tally t = {0u, 0u};
  check_fr(&t);
  check_fg(&t);
  if (t.failed != 0u)
    return 1;
  printf("fieldtool: %u checked\n", t.checked);
  return 0;
}
