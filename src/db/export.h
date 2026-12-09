/* The export decoder and term printer of the codebase database (S3 U5).
 * Decodes canonical tree bytes (the inverse of tree_encode) and prints
 * surface text for one definition (`def NAME : TYPE := BODY\n`). */
#ifndef TRUSTEE_DB_EXPORT_H
#define TRUSTEE_DB_EXPORT_H

#include <stdint.h>
#include <stdio.h>

#include "db/db.h"
#include "front/core.h"

/* Loads the named definition NAME from DB, decodes its 'term' and 'type'
   rows, and prints `def NAME : TYPE := BODY\n` into a malloc buffer *TEXT
   (the caller frees it). M is the checked domain with no program: its names
   are taken and its constructors provide field names for projections.
   Gives 0 (*TEXT set), 1 (no such name, bad row, or refused shape; *SHAPE
   names the reason, *TEXT NULL), or 2 (no memory, *TEXT NULL). */
int export_def_text(sqlite3 *db, const Machine *m, Arena *arena, const char *name, char **text, const char **shape);

/* Exports the named program definitions of DB to DIR/program.lang (S3 U6):
   one `def NAME : TYPE := BODY` line for each name, in hash-dependency order
   with the name order as the tie-break. A definition with 2 names gives 2
   lines. DIR must exist. Success: one JSON counts line {"names","defs"} on
   OUT, gives 0. Each failure prints one D-5 fault line
   {"fault":"export","hash","name","constraint","kind"} on OUT and writes no
   text: gives 1 (bad row, shape with no surface form, output that is the
   database, output that does not open) or 2 (no memory, write failure). */
int export_program(sqlite3 *db, const Machine *m, Arena *arena, const char *dir, FILE *out);

/* export_program on the definitions whose hash is one of the KEEP_COUNT
   hashes at KEEP (32 bytes each; KEEP NULL: all), into a malloc buffer *TEXT
   of *LEN bytes (the caller frees it; NULL when *LEN is 0). A reference to a
   definition that is not kept prints its stored name. Gives 0, or 1 or 2
   with one export fault line on OUT and *TEXT NULL. */
int export_text(sqlite3 *db, const Machine *m, Arena *arena, const unsigned char *keep, uint32_t keep_count, char **text, size_t *len, FILE *out);

/* Decodes the 'type' row of TYPE_HASH in DB and prints its surface text into
   ARENA. Gives 0 (*TEXT set), 1 (bad row or refused shape; *SHAPE names it)
   or 2 (no memory). */
int export_type_text(sqlite3 *db, const Machine *m, Arena *arena, const unsigned char type_hash[32], const char **text, const char **shape);

#endif
