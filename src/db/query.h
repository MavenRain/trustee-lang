/* The read verb of langc (S3 U7). Ported from notary-lang 215253e.
 * `langc [--kit] [--db PATH] query FORM ARG` on a database opened read-only.
 * Forms: name NAME, hash HASH, refs HASH, dependents HASH, history NAME,
 * callers HASH, type HASH, find-by-signature ARG.
 * HASH is 64 hex chars in either case. Output: one JSON object per line,
 * lowercase hex, lists sorted by name then hash; an empty list prints no
 * line and exits 0. A fault is one JSON fault line of design D-5. */
#ifndef TRUSTEE_DB_QUERY_H
#define TRUSTEE_DB_QUERY_H

#include <stdio.h>

#include "db/db.h"
#include "front/check.h"

/* The named term defs whose type_hash is ?1, in namespace ?2. The plan of
   this statement must use the index defs_type (gate: EXPLAIN QUERY PLAN
   through dbtool). */
#define QUERY_SIG_SQL \
  "SELECT n.name, d.hash FROM defs d CROSS JOIN names n ON n.hash = d.hash AND n.namespace = ?2" \
  " WHERE d.kind = 'term' AND d.type_hash = ?1 ORDER BY n.name, d.hash"

/* Environment for the forms that decode a type or check a text signature.
   DIAG NULL keeps the diagnostic of a refused signature local. OUT_LIMIT > 0
   stops the rows once ftell(out) is more than OUT_LIMIT; 0 is no limit. */
typedef struct {
  Arena *arena;
  const Machine *domain;
  CheckMode mode;
  Diag *diag;
  size_t out_limit;
} QueryEnv;

/* 1 when FORM is one of the 8 known query forms, else 0. */
int query_form_known(const char *form);

/* Runs FORM with ARG on DB using ENV (may be NULL for forms that do not need
   the domain) and prints the lines on OUT. Gives 0 (ok, also for an empty
   list), 1 (one JSON fault line {"fault":"query",..} on OUT) or 2 (FORM is
   not known; no line). */
int query_run_env(sqlite3 *db, const QueryEnv *env, const char *form, const char *arg, FILE *out);

/* query_run_env with ENV NULL. The forms that need a domain give the fault
   "no domain" and 1. */
int query_run(sqlite3 *db, const char *form, const char *arg, FILE *out);

#endif
