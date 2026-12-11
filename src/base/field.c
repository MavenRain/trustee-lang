/* Field arithmetic for BN254 Fr and Goldilocks (S4 U2d). See base/field.h. */
#include "base/field.h"

#include <stdio.h>
#include <string.h>

static const uint32_t fld_fr_r[FR_LIMBS] = {
  0xf0000001u, 0x43e1f593u, 0x79b97091u, 0x2833e848u,
  0x8181585du, 0xb85045b6u, 0xe131a029u, 0x30644e72u,
};

static const uint32_t fld_fr_r_m2[FR_LIMBS] = {
  0xefffffffu, 0x43e1f593u, 0x79b97091u, 0x2833e848u,
  0x8181585du, 0xb85045b6u, 0xe131a029u, 0x30644e72u,
};

static int fld_hex_nib(char c) {
  if (c >= '0' && c <= '9')
    return (int)(c - '0');
  if (c >= 'a' && c <= 'f')
    return 10 + (int)(c - 'a');
  return -1;
}

static int fld_fr_lt_r(const uint32_t w[FR_LIMBS]) {
  unsigned i;
  for (i = FR_LIMBS; i > 0u; i--) {
    if (w[i - 1u] != fld_fr_r[i - 1u])
      return w[i - 1u] < fld_fr_r[i - 1u] ? 1 : 0;
  }
  return 0;
}

int fr_is_zero(const Fe *a) {
  uint32_t acc = 0;
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++)
    acc |= a->w[i];
  return acc == 0u ? 1 : 0;
}

int fr_eq(const Fe *a, const Fe *b) {
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++) {
    if (a->w[i] != b->w[i])
      return 0;
  }
  return 1;
}

void fr_sub(Fe *out, const Fe *a, const Fe *b) {
  Fe t = *a;
  uint64_t borrow = 0;
  unsigned i;
  for (i = 0; i < FR_LIMBS; i++) {
    uint64_t d = (uint64_t)t.w[i] - (uint64_t)b->w[i] - borrow;
    t.w[i] = (uint32_t)d;
    borrow = d >> 63;
  }
  if (borrow != 0u) {
    uint64_t carry = 0;
    for (i = 0; i < FR_LIMBS; i++) {
      uint64_t s = (uint64_t)t.w[i] + (uint64_t)fld_fr_r[i] + carry;
      t.w[i] = (uint32_t)s;
      carry = s >> 32;
    }
  }
  *out = t;
}

void fr_neg(Fe *out, const Fe *a) {
  Fe zero;
  memset(&zero, 0, sizeof zero);
  fr_sub(out, &zero, a);
}

int fr_inv(Fe *out, const Fe *a) {
  Fe base;
  Fe acc;
  unsigned i;
  unsigned bit;
  if (fr_is_zero(a))
    return 0;
  base = *a;
  fr_from_u64(&acc, 1u);
  for (i = FR_LIMBS; i > 0u; i--) {
    uint32_t limb = fld_fr_r_m2[i - 1u];
    for (bit = 32u; bit > 0u; bit--) {
      fr_mul(&acc, &acc, &acc);
      if (((limb >> (bit - 1u)) & 1u) != 0u)
        fr_mul(&acc, &acc, &base);
    }
  }
  *out = acc;
  return 1;
}

int fr_from_hex(Fe *out, const char *hex, size_t len) {
  unsigned char be[32];
  size_t pos = 0;
  size_t rem;
  size_t k;
  if (len == 0u)
    return 0;
  for (k = 0; k < len; k++) {
    if (fld_hex_nib(hex[k]) < 0)
      return 0;
  }
  while (pos < len && hex[pos] == '0')
    pos++;
  rem = len - pos;
  if (rem > 64u)
    return 0;
  memset(be, 0, sizeof be);
  for (k = 0; k < rem; k++) {
    unsigned nib = (unsigned)fld_hex_nib(hex[len - 1u - k]);
    size_t idx = 31u - (k / 2u);
    if ((k & 1u) == 0u)
      be[idx] |= (unsigned char)nib;
    else
      be[idx] |= (unsigned char)(nib << 4);
  }
  return fr_from_be32(out, be);
}

void fr_to_hex(char out[67], const Fe *x) {
  unsigned k = FR_LIMBS - 1u;
  size_t pos;
  if (fr_is_zero(x)) {
    memcpy(out, "0x0", 4u);
    return;
  }
  while (k > 0u && x->w[k] == 0u)
    k--;
  pos = (size_t)snprintf(out, 67u, "0x%x", (unsigned)x->w[k]);
  while (k > 0u) {
    k--;
    pos += (size_t)snprintf(out + pos, 67u - pos, "%08x", (unsigned)x->w[k]);
  }
}

void fr_to_u64x4(uint64_t out[4], const Fe *x) {
  unsigned i;
  for (i = 0; i < 4u; i++)
    out[i] = (uint64_t)x->w[2u * i] | ((uint64_t)x->w[2u * i + 1u] << 32);
}

int fr_from_u64x4(Fe *out, const uint64_t in[4]) {
  Fe t;
  unsigned i;
  for (i = 0; i < 4u; i++) {
    t.w[2u * i] = (uint32_t)in[i];
    t.w[2u * i + 1u] = (uint32_t)(in[i] >> 32);
  }
  if (!fld_fr_lt_r(t.w))
    return 0;
  *out = t;
  return 1;
}

uint64_t fg_from_u64(uint64_t x) {
  return x >= FG_MODULUS ? x - FG_MODULUS : x;
}

uint64_t fg_add(uint64_t a, uint64_t b) {
  uint64_t s = a + b;
  if (s < a)
    s += FG_EPSILON;
  if (s >= FG_MODULUS)
    s -= FG_MODULUS;
  return s;
}

uint64_t fg_sub(uint64_t a, uint64_t b) {
  uint64_t d = a - b;
  if (a < b)
    d += FG_MODULUS;
  return d;
}

uint64_t fg_neg(uint64_t a) {
  return a == 0u ? 0u : FG_MODULUS - a;
}

uint64_t fg_mul(uint64_t a, uint64_t b) {
  uint64_t a0 = a & 0xffffffffULL;
  uint64_t a1 = a >> 32;
  uint64_t b0 = b & 0xffffffffULL;
  uint64_t b1 = b >> 32;
  uint64_t p00 = a0 * b0;
  uint64_t p01 = a0 * b1;
  uint64_t p10 = a1 * b0;
  uint64_t p11 = a1 * b1;
  uint64_t mid = (p00 >> 32) + (p01 & 0xffffffffULL) + (p10 & 0xffffffffULL);
  uint64_t lo = (p00 & 0xffffffffULL) | (mid << 32);
  uint64_t hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
  uint64_t hi_lo = hi & 0xffffffffULL;
  uint64_t hi_hi = hi >> 32;
  uint64_t t0 = lo - hi_hi;
  uint64_t t1 = hi_lo * FG_EPSILON;
  uint64_t sum;
  if (lo < hi_hi)
    t0 -= FG_EPSILON;
  sum = t0 + t1;
  if (sum < t0)
    sum += FG_EPSILON;
  if (sum >= FG_MODULUS)
    sum -= FG_MODULUS;
  return sum;
}

int fg_inv(uint64_t *out, uint64_t a) {
  uint64_t acc = 1u;
  uint64_t exp = FG_MODULUS - 2u;
  unsigned i;
  if (a == 0u)
    return 0;
  for (i = 64u; i > 0u; i--) {
    acc = fg_mul(acc, acc);
    if (((exp >> (i - 1u)) & 1u) != 0u)
      acc = fg_mul(acc, a);
  }
  *out = acc;
  return 1;
}

int fg_eq(uint64_t a, uint64_t b) {
  return a == b ? 1 : 0;
}

int fg_is_zero(uint64_t a) {
  return a == 0u ? 1 : 0;
}

int fg_from_be8(uint64_t *out, const unsigned char in[8]) {
  uint64_t v = 0;
  unsigned i;
  for (i = 0; i < 8u; i++)
    v = (v << 8) | (uint64_t)in[i];
  if (v >= FG_MODULUS)
    return 0;
  *out = v;
  return 1;
}

void fg_to_be8(unsigned char out[8], uint64_t x) {
  unsigned i;
  for (i = 0; i < 8u; i++)
    out[i] = (unsigned char)(x >> (56u - 8u * i));
}

int fg_from_hex(uint64_t *out, const char *hex, size_t len) {
  size_t pos = 0;
  size_t k;
  uint64_t v = 0;
  if (len == 0u)
    return 0;
  for (k = 0; k < len; k++) {
    if (fld_hex_nib(hex[k]) < 0)
      return 0;
  }
  while (pos < len && hex[pos] == '0')
    pos++;
  if (len - pos > 16u)
    return 0;
  for (k = pos; k < len; k++)
    v = (v << 4) | (uint64_t)fld_hex_nib(hex[k]);
  if (v >= FG_MODULUS)
    return 0;
  *out = v;
  return 1;
}

void fg_to_hex(char out[19], uint64_t x) {
  snprintf(out, 19u, "0x%llx", (unsigned long long)x);
}
