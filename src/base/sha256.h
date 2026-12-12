/* Host SHA-256 (FIPS 180-4) for the independent guest tests. */
#ifndef TRUSTEE_BASE_SHA256_H
#define TRUSTEE_BASE_SHA256_H

#include <stddef.h>

#define SHA256_DIGEST 32u

/* Hash size bytes and write the 32 digest bytes in standard order. */
void sha256(const unsigned char *data, size_t size, unsigned char digest[SHA256_DIGEST]);

#endif
