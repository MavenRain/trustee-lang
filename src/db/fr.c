/* The BN254 scalar field Fr (S3 U2, D-2). Ported byte for byte from
 * notary-lang 215253e src/db/fr.c (from barter-lang src/crypto/bn254.c),
 * with the modulus fixed to r. See db/fr.h.
 * Only this header comment differs from the pinned snapshot. */
#include "db/fr.h"

#include <string.h>

/* r = 21888242871839275222246405745257275088548364400416034343698204186575808495617,
 * the least significant limb first. */
static const uint32_t fr_r[FR_LIMBS] = {
  0xf0000001u, 0x43e1f593u, 0x79b97091u, 0x2833e848u,
  0x8181585du, 0xb85045b6u, 0xe131a029u, 0x30644e72u,
};

/* -1, 0 or 1 as A is less than, equal to or more than B. */
static int fr_cmp(const uint32_t *a, const uint32_t *b) {
  unsigned i;
  for (i = FR_LIMBS; i > 0; i--) {
    if (a[i - 1u] != b[i - 1u])
      return a[i - 1u] < b[i - 1u] ? -1 : 1;
  }
  return 0;
}

/* A = A - B modulo 2^256. Returns the borrow. */
static uint32_t fr_sub_limbs(uint32_t *a, const uint32_t *b) {
  uint64_t borrow = 0;
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++) {
    uint64_t d = (uint64_t)a[i] - b[i] - borrow;
    a[i] = (uint32_t)d;
    borrow = d >> 63;
  }
  return (uint32_t)borrow;
}

/* A = A + B modulo 2^256. Returns the carry. */
static uint32_t fr_add_limbs(uint32_t *a, const uint32_t *b) {
  uint64_t carry = 0;
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++) {
    uint64_t s = (uint64_t)a[i] + b[i] + carry;
    a[i] = (uint32_t)s;
    carry = s >> 32;
  }
  return (uint32_t)carry;
}

int fr_from_be32(Fe *out, const unsigned char in[32]) {
  Fe t;
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++)
    t.w[i] = (uint32_t)in[31u - 4u * i] | ((uint32_t)in[30u - 4u * i] << 8) | ((uint32_t)in[29u - 4u * i] << 16) |
             ((uint32_t)in[28u - 4u * i] << 24);
  if (fr_cmp(t.w, fr_r) >= 0)
    return 0;
  *out = t;
  return 1;
}

void fr_to_be32(unsigned char out[32], const Fe *x) {
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++) {
    out[31u - 4u * i] = (unsigned char)x->w[i];
    out[30u - 4u * i] = (unsigned char)(x->w[i] >> 8);
    out[29u - 4u * i] = (unsigned char)(x->w[i] >> 16);
    out[28u - 4u * i] = (unsigned char)(x->w[i] >> 24);
  }
}

void fr_from_u64(Fe *out, uint64_t n) {
  memset(out, 0, sizeof *out);
  out->w[0] = (uint32_t)n;
  out->w[1] = (uint32_t)(n >> 32);
}

void fr_add(Fe *out, const Fe *a, const Fe *b) {
  /* a + b < 2r < 2^256, so the carry is 0; the test stays as in the
     source. */
  Fe t = *a;
  uint32_t carry = fr_add_limbs(t.w, b->w);
  if (carry != 0 || fr_cmp(t.w, fr_r) >= 0)
    (void)fr_sub_limbs(t.w, fr_r);
  *out = t;
}

/* The number of zero bits above the top 1 bit of X (X is not 0). */
static unsigned fr_top_zeros(uint32_t x) {
  unsigned n;
  for (n = 0; n < 32u && (x & 0x80000000u) == 0; n++)
    x <<= 1;
  return n;
}

/* OUT = U modulo r for the 512-bit U (16 limbs, least significant first), by
 * Knuth algorithm D (TAOCP vol. 2, 4.3.1; divmnu of Hacker's Delight) on
 * 32-bit limbs with uint64_t intermediates. The top limb of r is not 0, so
 * N = 8 and the short division branch of the source is not here. D1 shifts r
 * and U left by S bits (S = 2), so that the top bit of r is 1. For each
 * quotient limb from the top, D3 estimates the limb from the top 2 limbs of
 * the partial remainder and corrects it with the third limb; the estimate is
 * then the true limb or 1 more. D4 subtracts the estimate times r. On a
 * borrow (the estimate is 1 more), D6 adds r back. The quotient is not kept.
 * D8 shifts the remainder right by S bits. */
static void fr_rem(Fe *out, const uint32_t *u) {
  uint32_t vn[FR_LIMBS];
  uint32_t un[2u * FR_LIMBS + 1u];
  unsigned n = FR_LIMBS;
  unsigned s = fr_top_zeros(fr_r[FR_LIMBS - 1u]);
  unsigned i;
  unsigned j;
  for (i = n - 1u; i > 0; i--)
    vn[i] = (uint32_t)(((uint64_t)fr_r[i] << s) | ((uint64_t)fr_r[i - 1u] >> (32u - s)));
  vn[0] = fr_r[0] << s;
  un[2u * FR_LIMBS] = (uint32_t)((uint64_t)u[2u * FR_LIMBS - 1u] >> (32u - s));
  for (i = 2u * FR_LIMBS - 1u; i > 0; i--)
    un[i] = (uint32_t)(((uint64_t)u[i] << s) | ((uint64_t)u[i - 1u] >> (32u - s)));
  un[0] = u[0] << s;
  for (j = 2u * FR_LIMBS - n + 1u; j > 0; j--) {
    unsigned k = j - 1u;
    uint64_t num = ((uint64_t)un[k + n] << 32) | un[k + n - 1u];
    uint64_t qhat = num / vn[n - 1u];
    uint64_t rhat = num % vn[n - 1u];
    uint64_t borrow = 0;
    while (qhat > 0xffffffffu || qhat * vn[n - 2u] > ((rhat << 32) | un[k + n - 2u])) {
      qhat--;
      rhat += vn[n - 1u];
      if (rhat > 0xffffffffu)
        break;
    }
    for (i = 0; i < n; i++) {
      uint64_t p = qhat * vn[i] + borrow;
      uint32_t lo = (uint32_t)p;
      borrow = (p >> 32) + (un[i + k] < lo ? 1u : 0u);
      un[i + k] -= lo;
    }
    if ((uint64_t)un[k + n] < borrow) {
      uint64_t carry = 0;
      un[k + n] = (uint32_t)((uint64_t)un[k + n] - borrow);
      for (i = 0; i < n; i++) {
        uint64_t t = (uint64_t)un[i + k] + vn[i] + carry;
        un[i + k] = (uint32_t)t;
        carry = t >> 32;
      }
      un[k + n] += (uint32_t)carry;
    } else {
      un[k + n] -= (uint32_t)borrow;
    }
  }
  for (i = 0; i < n; i++)
    out->w[i] = (uint32_t)(((uint64_t)un[i] >> s) | ((uint64_t)un[i + 1u] << (32u - s)));
}

void fr_mul(Fe *out, const Fe *a, const Fe *b) {
  uint32_t p[2u * FR_LIMBS];
  unsigned i;
  unsigned j;
  memset(p, 0, sizeof p);
  for (i = 0; i < FR_LIMBS; i++) {
    uint64_t carry = 0;
    for (j = 0; j < FR_LIMBS; j++) {
      uint64_t t = (uint64_t)a->w[i] * b->w[j] + p[i + j] + carry;
      p[i + j] = (uint32_t)t;
      carry = t >> 32;
    }
    p[i + FR_LIMBS] = (uint32_t)carry;
  }
  fr_rem(out, p);
}
