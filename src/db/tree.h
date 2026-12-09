/* The canonical bytes of a checked core tree (S3 U3, design D-1). Ported
 * from notary-lang 215253e; the word node is new. The input is the checked
 * Core of a definition (Machine defs[i].body) or the quote of its type.
 * Bytes: a fixed tag byte for each node, a LEB128 de Bruijn index for a bound
 * variable, the 32-byte hash for a ref to a program definition, the name
 * bytes for a ref to a domain or kit item, Nat as 8 bytes big-endian, a word
 * as its sort byte and 32 bytes big-endian. Binder names, spans and comments
 * are not in the bytes. Encoding version 1 (the version element of p2_hash). */
#ifndef TRUSTEE_DB_TREE_H
#define TRUSTEE_DB_TREE_H

#include <stddef.h>

#include "front/core.h"

#define TREE_HASH_BYTES 32u

typedef struct {
  unsigned char *bytes;
  size_t len;
  size_t cap;
  int failed;
} TreeBuf;

/* The hashes of the program definitions: HASHES[i * TREE_HASH_BYTES] is the
 * def hash of definition i when KNOWN[i] is 1. Each ref points back, so the
 * hash of a ref is known before its user. A ref with no known hash (a
 * definition that refers to itself or to a later definition) fails the
 * buffer. */
typedef struct {
  const Machine *m;
  const unsigned char *hashes;
  const unsigned char *known;
  /* When not NULL: USED[i] gets 1 for each program definition i that the
     encoded tree refers to (the refs rows of S3 U4). */
  unsigned char *used;
} TreeRefs;

void tree_buf_init(TreeBuf *buf);
void tree_buf_free(TreeBuf *buf);
/* Appends the canonical bytes of C (NULL gives the absent tag). Sets
 * buf->failed on a ref with no known hash, an unknown name, an unknown kind
 * or no memory; a failed buffer gets no more bytes. */
void tree_encode(TreeBuf *buf, const TreeRefs *refs, const Core *c);

/* Walks one canonical tree of LEN bytes and rewrites each 32-byte DEF ref
 * that equals OLDS[k * TREE_HASH_BYTES] to NEWS[k * TREE_HASH_BYTES] for
 * 0 <= k < PAIRS. When OUT is NULL, counts matches only. When HITS is not
 * NULL, *HITS gets the count of rewritten refs. Gives 1 on success, or 0 on
 * malformed bytes, bad arguments or no memory. */
int tree_map_refs(TreeBuf *out, const unsigned char *bytes, size_t len,
                  const unsigned char *olds, const unsigned char *news,
                  size_t pairs, size_t *hits);

#endif
