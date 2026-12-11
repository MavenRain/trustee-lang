/* The checker hash build tool (S3 U4, design D-8). It is not a part of the
 * database library: the Makefile builds it alone and runs it to write
 * build/checker_hash.h. The checker hash is p2_hash of the source files of
 * the checker. For each file, in list order, the hashed bytes are the path,
 * one NUL byte, the file length as 8 bytes big-endian, then the file bytes.
 * Usage:
 *   checkerhashtool list             print the file list, one path for each
 *                                    line
 *   checkerhashtool hex ROOT         print the hash of the files below ROOT
 *                                    as 64 lowercase hex digits
 *   checkerhashtool header ROOT OUT  write the C header OUT
 * A failure gives status 1; a usage error gives status 2. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "db/poseidon2.h"

#define CHECKER_HASH_BYTES 32u
#define CHECKER_PATH_BYTES 1024u
#define CHECKER_SIZE_BYTES 8u

/* Each .c and .h file of src/front/ in byte order, the field arithmetic
 * dependencies, then src/db/tree.c, domain/domain.lang, and src/ir.h. */
static const char *const CHECKER_FILES[] = {
  "src/front/ast.h",
  "src/front/base.c",
  "src/front/base.h",
  "src/front/check.c",
  "src/front/check.h",
  "src/front/contract.c",
  "src/front/contract.h",
  "src/front/core.h",
  "src/front/eval.c",
  "src/front/front.c",
  "src/front/front.h",
  "src/front/lexer.c",
  "src/front/lexer.h",
  "src/front/parser.c",
  "src/front/parser.h",
  "src/front/u256.c",
  "src/front/u256.h",
  "src/base/field.c",
  "src/base/field.h",
  "src/db/fr.c",
  "src/db/fr.h",
  "src/db/tree.c",
  "domain/domain.lang",
  "src/ir.h",
};

#define CHECKER_FILE_COUNT (sizeof CHECKER_FILES / sizeof CHECKER_FILES[0])

typedef struct {
  unsigned char *bytes;
  size_t len;
  size_t cap;
} CheckerBuf;

/* Appends the N bytes at SRC. Gives 0 when there is no memory. */
static int checker_append(CheckerBuf *buf, const void *src, size_t n) {
  if (buf->len + n > buf->cap) {
    size_t cap = buf->cap == 0 ? 65536u : buf->cap;
    unsigned char *grown;
    while (cap < buf->len + n)
      cap *= 2u;
    grown = realloc(buf->bytes, cap);
    if (grown == NULL) return 0;
    buf->bytes = grown;
    buf->cap = cap;
  }
  if (n != 0) memcpy(buf->bytes + buf->len, src, n);
  buf->len += n;
  return 1;
}

/* Appends the frame of the file NAME below ROOT: the path NAME, one NUL
   byte, the length as 8 bytes big-endian, then the file bytes. */
static int checker_file(CheckerBuf *buf, const char *root, const char *name) {
  char path[CHECKER_PATH_BYTES];
  unsigned char chunk[4096];
  unsigned char size[CHECKER_SIZE_BYTES] = {0};
  unsigned long long total = 0;
  size_t at = 0;
  size_t n = 0;
  unsigned i;
  FILE *f;
  int ok;
  int width = snprintf(path, sizeof path, "%s/%s", root, name);
  if (width < 0 || (size_t)width >= sizeof path) return 0;
  f = fopen(path, "rb");
  if (f == NULL) return 0;
  ok = checker_append(buf, name, strlen(name) + 1u) && checker_append(buf, size, sizeof size);
  if (ok) at = buf->len - sizeof size;
  while (ok && (n = fread(chunk, 1, sizeof chunk, f)) > 0) {
    ok = checker_append(buf, chunk, n);
    total += n;
  }
  ok = ok && !ferror(f);
  fclose(f);
  for (i = 0; ok && i < CHECKER_SIZE_BYTES; i++)
    buf->bytes[at + i] = (unsigned char)(total >> (8u * (CHECKER_SIZE_BYTES - 1u - i)));
  return ok;
}

/* OUT gets the checker hash of the listed files below ROOT. */
static int checker_hash(unsigned char out[CHECKER_HASH_BYTES], const char *root) {
  CheckerBuf buf = {NULL, 0, 0};
  P2Params p;
  size_t i;
  int ok = 1;
  for (i = 0; ok && i < CHECKER_FILE_COUNT; i++) {
    ok = checker_file(&buf, root, CHECKER_FILES[i]);
    if (!ok) fprintf(stderr, "checkerhashtool: cannot read %s/%s\n", root, CHECKER_FILES[i]);
  }
  if (ok) {
    p2_params(&p);
    p2_hash(out, &p, buf.bytes, buf.len);
  }
  free(buf.bytes);
  return ok;
}

static int checker_header(const char *root, const char *out_path) {
  unsigned char hash[CHECKER_HASH_BYTES];
  FILE *out;
  unsigned i;
  int ok;
  if (!checker_hash(hash, root)) return 1;
  out = fopen(out_path, "w");
  if (out == NULL) {
    fprintf(stderr, "checkerhashtool: cannot write %s\n", out_path);
    return 1;
  }
  fputs("/* Made by src/db/checkerhashtool.c (S3 U4, design D-8). Do not edit. */\n"
        "#ifndef TRUSTEE_CHECKER_HASH_H\n"
        "#define TRUSTEE_CHECKER_HASH_H\n\n"
        "static const unsigned char CHECKER_HASH[32] = {", out);
  for (i = 0; i < CHECKER_HASH_BYTES; i++)
    fprintf(out, "%s0x%02x,", i % 8u == 0 ? "\n  " : " ", hash[i]);
  fputs("\n};\n\n#endif\n", out);
  ok = fflush(out) == 0 && !ferror(out);
  ok = fclose(out) == 0 && ok;
  if (!ok) fprintf(stderr, "checkerhashtool: cannot write %s\n", out_path);
  return ok ? 0 : 1;
}

int main(int argc, char **argv) {
  unsigned char hash[CHECKER_HASH_BYTES];
  size_t i;
  if (argc == 2 && strcmp(argv[1], "list") == 0) {
    for (i = 0; i < CHECKER_FILE_COUNT; i++)
      puts(CHECKER_FILES[i]);
    return 0;
  }
  if (argc == 3 && strcmp(argv[1], "hex") == 0) {
    if (!checker_hash(hash, argv[2])) return 1;
    for (i = 0; i < CHECKER_HASH_BYTES; i++)
      printf("%02x", hash[i]);
    putchar('\n');
    return 0;
  }
  if (argc == 4 && strcmp(argv[1], "header") == 0)
    return checker_header(argv[2], argv[3]);
  fputs("usage: checkerhashtool list | checkerhashtool hex ROOT | checkerhashtool header ROOT OUT\n", stderr);
  return 2;
}
