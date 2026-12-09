/* The definition hash and the writer of the codebase (S3 U3, S3 U4, design
 * D-1). Ported from notary-lang 215253e. The def hash is p2_hash of the term
 * bytes followed by the 32-byte type hash, so alpha-equal bodies at one type
 * share a hash and one body at two types gets two hashes. A ref in a tree
 * carries the def hash. The type tree is its own defs row (kind 'type',
 * hash = type_hash, type_hash NULL). store_add is the writer of S3 U4: defs,
 * refs, names, checks and txlog rows in one transaction. */
#ifndef TRUSTEE_DB_STORE_H
#define TRUSTEE_DB_STORE_H

#include <stdint.h>
#include <stdio.h>

#include "db/db.h"
#include "db/poseidon2.h"
#include "db/tree.h"

/* The namespace of the names rows of program definitions. */
#define STORE_NAMESPACE "program"

/* The outside dependents of the hash ?1: the named defs that reach it over
   refs, stepping only through named hashes. ?2 is the namespace; the columns
   are name, hash. Shared with query.c (S3 U7). */
#define STORE_DEPENDENTS_SQL \
  "WITH RECURSIVE dep(h) AS (SELECT r.from_hash FROM refs r JOIN names n ON n.hash = r.from_hash WHERE r.to_hash = ?1" \
  " UNION SELECT r.from_hash FROM refs r JOIN dep ON r.to_hash = dep.h JOIN names n ON n.hash = r.from_hash)" \
  " SELECT DISTINCT n.name, n.hash FROM names n JOIN dep ON n.hash = dep.h WHERE n.namespace = ?2"

/* The canonical bytes of one definition and the hash of its type. */
typedef struct {
  TreeBuf term;
  TreeBuf type;
  unsigned char type_hash[TREE_HASH_BYTES];
} StoreDef;

/* The kind field of a fault line (D-5): a refused definition, a type
   constraint of a dependent, or a database fault (D-4). */
typedef enum {
  STORE_KIND_DEFINITION,
  STORE_KIND_TYPE,
  STORE_KIND_DB
} StoreFaultKind;

/* OUT = p2_hash(term bytes ++ TYPE_HASH). Gives 0 when there is no memory. */
int store_def_hash(unsigned char out[TREE_HASH_BYTES], const P2Params *p, const TreeBuf *term, const unsigned char type_hash[TREE_HASH_BYTES]);

/* Encodes and hashes program definition I. REFS points at HASHES and KNOWN.
   Gives 1 on success: then HASHES + I * 32 holds the def hash and KNOWN[I]
   is 1. The caller frees OUT->term and OUT->type in each case. */
int store_hash_def(StoreDef *out, Machine *m, const P2Params *p, const TreeRefs *refs, unsigned char *hashes, unsigned char *known, uint32_t i);

/* TEXT as a JSON string on OUT. */
void store_json(FILE *out, const char *text);

/* One JSON fault line {"fault":VERB,"hash","name","constraint","kind"} on
   OUT (D-5). HASH NULL gives an empty hash. The kind text is "definition",
   "type constraint" or "db"; the constraint of a "db" fault is the DbFault
   text (Busy, Full or Corrupt). */
void store_fault_line(FILE *out, const char *verb, const unsigned char *hash, const char *name, const char *constraint, StoreFaultKind kind);

/* The re-check hook of store_add (S3 U8). KEEP holds KEEP_COUNT stored
   hashes (32 bytes each): the dependents that need a checker call and the
   stored definitions that they refer to. The hook checks the file text and
   then the export text of KEEP as one program. It gives the checked Machine
   (it must stay valid until store_add returns), or NULL. The hook can print
   one fault line on OUT before a NULL; then it sets *PRINTED to 1. */
typedef Machine *(*StoreRecheck)(void *ctx, sqlite3 *db, const Machine *m, const unsigned char *keep, uint32_t keep_count, FILE *out, int *printed);

/* Stores the program definitions of M in DB in one BEGIN IMMEDIATE ..
   COMMIT: a 'type' and a 'term' defs row, the refs of the term, a names
   row, a checks row (kind 'typed', with CHECKER_HASH, D-8) for each
   definition, and one txlog row. A second add of the same definitions gives
   0 new rows. A name that points at another hash OLD moves (the update
   rule of S3 U8). The named definitions outside M that reach OLD through
   refs or unfolds rows are its dependents. A dependent with an unfolds row
   to a changed hash gets a checker call: ONE call of RECHECK for all of
   them (RECHECK NULL: the fault "repoint with dependents"; a NULL result:
   the fault "re-check failed", kind "definition"). Each other dependent is
   rehashed with no checker call: its term bytes get the new hashes and its
   refs, unfolds, checks and names rows follow. A new type of a repointed
   name with a direct dependent outside M refuses the add ("type change
   with dependents: NAMES", kind "type constraint"). Success: one JSON
   counts line on OUT (it has "rehashed" and "rechecked"), gives 0. A
   failure: ROLLBACK, one JSON fault line on OUT, gives 1. */
int store_add(sqlite3 *db, Machine *m, const unsigned char checker_hash[TREE_HASH_BYTES], StoreRecheck recheck, void *ctx, FILE *out);

/* Renames the program name OLD to NEW_NAME in one BEGIN IMMEDIATE .. COMMIT
   (S3 U7, gate fact 2): 1 names row changes and 1 txlog row (verb 'rename',
   names [OLD, NEW_NAME]) is added, so the change count of the transaction
   is 2 for each database size. No defs, refs or checks row changes. Success:
   one JSON counts line on OUT, gives 0. A refusal ("no name": OLD is absent;
   "same name"; "name taken": NEW_NAME is used; "invalid name": NEW_NAME
   is not one permitted program identifier; kind "definition") or a
   database fault: ROLLBACK, one JSON fault line on OUT, gives 1. */
int store_rename(sqlite3 *db, const char *old, const char *new_name, FILE *out);

#endif
