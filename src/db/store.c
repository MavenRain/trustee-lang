/* The definition hash (S3 U3) and the writer (S3 U4) of the codebase. See
 * store.h. */
#include <stdlib.h>
#include <string.h>

#include "db/store.h"
#include "front/check.h"
#include "front/front.h"
#include "front/lexer.h"

#define STORE_TEXT_BYTES 200u

/* One bound value: TEXT when not NULL, else the LEN bytes at BLOB, else NULL. */
typedef struct {
  const unsigned char *blob;
  size_t len;
  const char *text;
} StoreArg;

typedef struct {
  sqlite3 *db;
  const char *verb;             /* the txlog verb and the fault tag */
  const unsigned char *checker; /* the checker_hash of each checks row (D-8) */
  sqlite3_str *named;           /* JSON array of the names inserted or moved */
  sqlite3_str *repointed;       /* JSON array of the moved names */
  sqlite3_str *fresh;           /* JSON array of the new term hashes */
  char *counts;                 /* the txlog counts text, also the success line */
  unsigned defs;
  unsigned types;
  unsigned refs;
  unsigned names;
  unsigned moved;
  unsigned rehashed;  /* the members of H with a new hash (S3 U8) */
  unsigned rechecked; /* the members of R (S3 U8) */
  int printed;        /* the re-check hook printed the fault line */
  int faulted;
  StoreFaultKind fault_kind;
  int fault_has_hash;
  unsigned char fault_hash[TREE_HASH_BYTES];
  char fault_name[STORE_TEXT_BYTES];
  char fault_constraint[STORE_TEXT_BYTES];
} StoreRun;

int store_def_hash(unsigned char out[TREE_HASH_BYTES], const P2Params *p, const TreeBuf *term, const unsigned char type_hash[TREE_HASH_BYTES]) {
  unsigned char *joined = malloc(term->len + TREE_HASH_BYTES);
  if (joined == NULL) return 0;
  if (term->len != 0) memcpy(joined, term->bytes, term->len);
  memcpy(joined + term->len, type_hash, TREE_HASH_BYTES);
  p2_hash(out, p, joined, term->len + TREE_HASH_BYTES);
  free(joined);
  return 1;
}

int store_hash_def(StoreDef *out, Machine *m, const P2Params *p, const TreeRefs *refs, unsigned char *hashes, unsigned char *known, uint32_t i) {
  tree_buf_init(&out->term);
  tree_buf_init(&out->type);
  tree_encode(&out->term, refs, m->defs[i].body);
  tree_encode(&out->type, refs, m->defs[i].type == NULL ? NULL : quote_value(m, 0, m->defs[i].type));
  if (out->term.failed || out->type.failed) return 0;
  p2_hash(out->type_hash, p, out->type.bytes, out->type.len);
  if (!store_def_hash(hashes + (size_t)i * TREE_HASH_BYTES, p, &out->term, out->type_hash)) return 0;
  known[i] = 1;
  return 1;
}

static StoreArg store_blob(const unsigned char *blob, size_t len) {
  StoreArg a;
  a.blob = blob;
  a.len = len;
  a.text = NULL;
  return a;
}

static StoreArg store_text(const char *text) {
  StoreArg a;
  a.blob = NULL;
  a.len = 0;
  a.text = text;
  return a;
}

/* Keeps the first fault. Gives 0. */
static int store_fault(StoreRun *run, StoreFaultKind kind, const unsigned char *hash, const char *name, const char *constraint) {
  if (run->faulted) return 0;
  run->faulted = 1;
  run->fault_kind = kind;
  run->fault_has_hash = hash != NULL;
  if (hash != NULL) memcpy(run->fault_hash, hash, TREE_HASH_BYTES);
  snprintf(run->fault_name, sizeof run->fault_name, "%s", name == NULL ? "" : name);
  snprintf(run->fault_constraint, sizeof run->fault_constraint, "%s", constraint);
  return 0;
}

/* A database fault: the DbFault text of the SQLite result code RC (D-4). */
static int store_db_fault(StoreRun *run, int rc, const unsigned char *hash, const char *name) {
  return store_fault(run, STORE_KIND_DB, hash, name, db_fault_text(db_fault(rc & 0xff)));
}

/* Prepares SQL, binds ARGS, steps once. Gives SQLITE_ROW, SQLITE_DONE,
   SQLITE_MISMATCH (column 0 is not a 32-byte blob) or the extended error
   code. On a row, BLOB_OUT (when not NULL) gets column 0. */
static int store_step(sqlite3 *db, const char *sql, const StoreArg *args, int n, unsigned char *blob_out) {
  sqlite3_stmt *stmt = NULL;
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  int k;
  for (k = 0; k < n && rc == SQLITE_OK; k++)
    rc = args[k].text != NULL ? sqlite3_bind_text(stmt, k + 1, args[k].text, -1, SQLITE_STATIC)
         : args[k].blob != NULL ? sqlite3_bind_blob(stmt, k + 1, args[k].blob, (int)args[k].len, SQLITE_STATIC)
                                : sqlite3_bind_null(stmt, k + 1);
  if (rc == SQLITE_OK) rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW && blob_out != NULL) {
    if (sqlite3_column_bytes(stmt, 0) == (int)TREE_HASH_BYTES && sqlite3_column_blob(stmt, 0) != NULL)
      memcpy(blob_out, sqlite3_column_blob(stmt, 0), TREE_HASH_BYTES);
    else
      rc = SQLITE_MISMATCH;
  }
  if (rc != SQLITE_ROW && rc != SQLITE_DONE && rc != SQLITE_MISMATCH) rc = sqlite3_extended_errcode(db);
  sqlite3_finalize(stmt);
  return rc;
}

static int store_exec(StoreRun *run, const char *sql) {
  int rc = sqlite3_exec(run->db, sql, NULL, NULL, NULL);
  return rc == SQLITE_OK ? 1 : store_db_fault(run, rc, NULL, "");
}

static void store_hex(sqlite3_str *s, const unsigned char *hash) {
  unsigned i;
  for (i = 0; i < TREE_HASH_BYTES; i++)
    sqlite3_str_appendf(s, "%02x", hash[i]);
}

/* A comma before each item but the first ("[" is the first char). */
static void store_comma(sqlite3_str *s) {
  if (sqlite3_str_length(s) > 1) sqlite3_str_appendchar(s, 1, ',');
}

/* Appends "NAME" to the JSON array S (NAME is an identifier). */
static void store_name_item(sqlite3_str *s, const char *name) {
  store_comma(s);
  sqlite3_str_appendf(s, "\"%s\"", name);
}

/* INSERT OR IGNORE: a defs row is immutable, so a second add of one hash
   writes nothing and counts nothing. */
static int store_insert_def(StoreRun *run, const unsigned char *hash, const char *kind, const TreeBuf *tree, const unsigned char *type_hash, const char *name) {
  StoreArg a[4];
  int rc;
  a[0] = store_blob(hash, TREE_HASH_BYTES);
  a[1] = store_text(kind);
  a[2] = store_blob(tree->bytes, tree->len);
  a[3] = store_blob(type_hash, TREE_HASH_BYTES);
  rc = store_step(run->db, "INSERT OR IGNORE INTO defs (hash, kind, tree, type_hash) VALUES (?1, ?2, ?3, ?4)", a, 4, NULL);
  if (rc != SQLITE_DONE) return store_db_fault(run, rc, hash, name);
  if (sqlite3_changes(run->db) == 0) return 1;
  if (strcmp(kind, "term") != 0) {
    run->types++;
    return 1;
  }
  run->defs++;
  store_comma(run->fresh);
  sqlite3_str_appendchar(run->fresh, 1, '"');
  store_hex(run->fresh, hash);
  sqlite3_str_appendchar(run->fresh, 1, '"');
  return 1;
}

/* The 'typed' checks row with the checker hash of this run (D-8). The
   definition got a checker call in this run, so a row of another checker
   hash is replaced (S3 U9, Q-S3-4). The UPDATE touches the row of HASH
   only: each other row keeps its checker hash. */
static int store_check(StoreRun *run, const unsigned char *hash, const char *name) {
  StoreArg a[2];
  int rc;
  a[0] = store_blob(hash, TREE_HASH_BYTES);
  a[1] = store_blob(run->checker, TREE_HASH_BYTES);
  rc = store_step(run->db, "INSERT OR IGNORE INTO checks (hash, checker_hash, kind, verdict, cost) VALUES (?1, ?2, 'typed', 'ok', 0)", a, 2, NULL);
  if (rc == SQLITE_DONE)
    rc = store_step(run->db, "UPDATE checks SET checker_hash = ?2, verdict = 'ok', cost = 0 WHERE hash = ?1 AND kind = 'typed' AND checker_hash <> ?2", a, 2, NULL);
  return rc == SQLITE_DONE ? 1 : store_db_fault(run, rc, hash, name);
}

/* The lookup of S3 U9: *NOW gets 1 when HASH has a 'typed' row for the
   checker hash of RUN, else 0 (a row of another checker hash, or no row).
   Gives 1, or 0 after a "db" fault. */
static int store_checked(StoreRun *run, const unsigned char *hash, int *now) {
  unsigned char got[TREE_HASH_BYTES];
  StoreArg a[1];
  int rc;
  a[0] = store_blob(hash, TREE_HASH_BYTES);
  rc = store_step(run->db, "SELECT checker_hash FROM checks WHERE hash = ?1 AND kind = 'typed'", a, 1, got);
  *now = rc == SQLITE_ROW && memcmp(got, run->checker, TREE_HASH_BYTES) == 0;
  return rc == SQLITE_ROW || rc == SQLITE_DONE || store_db_fault(run, rc == SQLITE_MISMATCH ? SQLITE_CORRUPT : rc, hash, "");
}

static int store_ref(StoreRun *run, const unsigned char *from, const unsigned char *to, const char *name) {
  StoreArg a[2];
  int rc;
  a[0] = store_blob(from, TREE_HASH_BYTES);
  a[1] = store_blob(to, TREE_HASH_BYTES);
  rc = store_step(run->db, "INSERT OR IGNORE INTO refs (from_hash, to_hash) VALUES (?1, ?2)", a, 2, NULL);
  if (rc != SQLITE_DONE) return store_db_fault(run, rc, from, name);
  run->refs += (unsigned)sqlite3_changes(run->db);
  return 1;
}

static int store_unfold(StoreRun *run, const unsigned char *from, const unsigned char *to, const char *name) {
  StoreArg a[2];
  int rc;
  a[0] = store_blob(from, TREE_HASH_BYTES);
  a[1] = store_blob(to, TREE_HASH_BYTES);
  rc = store_step(run->db, "INSERT OR IGNORE INTO unfolds (from_hash, to_hash) VALUES (?1, ?2)", a, 2, NULL);
  return rc == SQLITE_DONE ? 1 : store_db_fault(run, rc, from, name);
}

/* 1 when NAME is the name of a program definition of M. */
static int store_in_machine(const Machine *m, const char *name) {
  uint32_t i;
  int hit = 0;
  for (i = 0; i < m->def_count && !hit; i++)
    hit = m->defs[i].origin == ORIGIN_PROGRAM && strcmp(m->defs[i].name, name) == 0;
  return hit;
}

/* A new name gets a row. A name at another hash moves; store_add handles
   the dependents of the old hash (the update rule of S3 U8). */
static int store_name(StoreRun *run, const unsigned char *hash, const char *name) {
  unsigned char old[TREE_HASH_BYTES];
  StoreArg a[3];
  int rc;
  a[0] = store_text(STORE_NAMESPACE);
  a[1] = store_text(name);
  a[2] = store_blob(hash, TREE_HASH_BYTES);
  rc = store_step(run->db, "SELECT hash FROM names WHERE namespace = ?1 AND name = ?2", a, 2, old);
  if (rc == SQLITE_DONE) {
    rc = store_step(run->db, "INSERT INTO names (namespace, name, hash) VALUES (?1, ?2, ?3)", a, 3, NULL);
    if (rc != SQLITE_DONE) return store_db_fault(run, rc, hash, name);
    run->names++;
    store_name_item(run->named, name);
    return 1;
  }
  if (rc != SQLITE_ROW) return store_db_fault(run, rc, hash, name);
  if (memcmp(old, hash, TREE_HASH_BYTES) == 0) return 1;
  rc = store_step(run->db, "UPDATE names SET hash = ?3 WHERE namespace = ?1 AND name = ?2", a, 3, NULL);
  if (rc != SQLITE_DONE) return store_db_fault(run, rc, hash, name);
  run->moved++;
  store_name_item(run->named, name);
  store_name_item(run->repointed, name);
  return 1;
}

static int store_one(StoreRun *run, Machine *m, const P2Params *p, const TreeRefs *refs, unsigned char *hashes, unsigned char *known, unsigned char *used, uint32_t i) {
  const char *name = m->defs[i].name;
  const unsigned char *hash = hashes + (size_t)i * TREE_HASH_BYTES;
  const UnfoldRec *u;
  StoreDef d;
  uint32_t j;
  int ok;
  memset(used, 0, m->def_count);
  ok = store_hash_def(&d, m, p, refs, hashes, known, i) ? 1 : store_fault(run, STORE_KIND_DEFINITION, NULL, name, "no canonical bytes");
  ok = ok && store_insert_def(run, d.type_hash, "type", &d.type, NULL, name);
  ok = ok && store_insert_def(run, hash, "term", &d.term, d.type_hash, name);
  ok = ok && store_check(run, hash, name);
  for (j = 0; ok && j < m->def_count; j++)
    ok = !used[j] || store_ref(run, hash, hashes + (size_t)j * TREE_HASH_BYTES, name);
  for (u = m->defs[i].unfolds; ok && u != NULL; u = u->next) {
    if (u->def >= m->def_count || m->defs[u->def].origin != ORIGIN_PROGRAM)
      continue;
    ok = known[u->def]
         ? store_unfold(run, hash, hashes + (size_t)u->def * TREE_HASH_BYTES, name)
         : store_fault(run, STORE_KIND_DEFINITION, hash, name, "no unfold hash");
  }
  ok = ok && store_name(run, hash, name);
  tree_buf_free(&d.term);
  tree_buf_free(&d.type);
  return ok;
}

/* The text of the JSON array *S with its "]"; *S becomes NULL. */
static char *store_array_finish(sqlite3_str **s) {
  char *text;
  sqlite3_str_appendchar(*s, 1, ']');
  text = sqlite3_str_finish(*s);
  *s = NULL;
  return text;
}

/* The txlog row of the run; gov_proof is NULL (the governor is a later
   slice). */
static int store_txlog(StoreRun *run) {
  char *named = store_array_finish(&run->named);
  char *repointed = store_array_finish(&run->repointed);
  char *fresh = store_array_finish(&run->fresh);
  StoreArg a[5];
  int rc = SQLITE_NOMEM;
  run->counts = sqlite3_mprintf("{\"defs\":%u,\"types\":%u,\"refs\":%u,\"names\":%u,\"repointed\":%u,\"rehashed\":%u,\"rechecked\":%u}", run->defs, run->types, run->refs, run->names, run->moved, run->rehashed, run->rechecked);
  if (named != NULL && repointed != NULL && fresh != NULL && run->counts != NULL) {
    a[0] = store_text(run->verb);
    a[1] = store_text(named);
    a[2] = store_text(repointed);
    a[3] = store_text(fresh);
    a[4] = store_text(run->counts);
    rc = store_step(run->db, "INSERT INTO txlog (verb, names, repointed, new_hashes, counts, gov_proof) VALUES (?1, ?2, ?3, ?4, ?5, NULL)", a, 5, NULL);
  }
  sqlite3_free(named);
  sqlite3_free(repointed);
  sqlite3_free(fresh);
  return rc == SQLITE_DONE ? 1 : store_db_fault(run, rc, NULL, "");
}

void store_json(FILE *out, const char *text) {
  const unsigned char *c;
  fputc('"', out);
  for (c = (const unsigned char *)text; *c != '\0'; c++) {
    if (*c == '"' || *c == '\\') fputc('\\', out);
    if (*c < 0x20u)
      fprintf(out, "\\u%04x", (unsigned)*c);
    else
      fputc(*c, out);
  }
  fputc('"', out);
}

static const char *store_kind_text(StoreFaultKind kind) {
  switch (kind) {
    case STORE_KIND_DEFINITION: return "definition";
    case STORE_KIND_TYPE: return "type constraint";
    case STORE_KIND_DB: return "db";
  }
  return "db";
}

void store_fault_line(FILE *out, const char *verb, const unsigned char *hash, const char *name, const char *constraint, StoreFaultKind kind) {
  unsigned i;
  fputs("{\"fault\":", out);
  store_json(out, verb);
  fputs(",\"hash\":\"", out);
  for (i = 0; hash != NULL && i < TREE_HASH_BYTES; i++)
    fprintf(out, "%02x", hash[i]);
  fputs("\",\"name\":", out);
  store_json(out, name == NULL ? "" : name);
  fputs(",\"constraint\":", out);
  store_json(out, constraint == NULL ? "" : constraint);
  fputs(",\"kind\":", out);
  store_json(out, store_kind_text(kind));
  fputs("}\n", out);
}

static void store_print_fault(const StoreRun *run, FILE *out) {
  store_fault_line(out, run->verb, run->fault_has_hash ? run->fault_hash : NULL, run->fault_name, run->fault_constraint, run->fault_kind);
}

/* Fresh HASHES, KNOWN and USED slots for M (the old ones are freed); REFS
   points at them. */
static int store_slots(StoreRun *run, Machine *m, TreeRefs *refs, unsigned char **hashes, unsigned char **known, unsigned char **used) {
  size_t slots = m->def_count == 0 ? 1u : (size_t)m->def_count;
  free(*hashes);
  free(*known);
  free(*used);
  *hashes = calloc(slots, TREE_HASH_BYTES);
  *known = calloc(slots, 1);
  *used = calloc(slots, 1);
  refs->m = m;
  refs->hashes = *hashes;
  refs->known = *known;
  refs->used = *used;
  return *hashes != NULL && *known != NULL && *used != NULL ? 1 : store_db_fault(run, SQLITE_NOMEM, NULL, "");
}

/* A run of VERB on DB: no fault, zero counts, three JSON arrays "[". */
static void store_run_init(StoreRun *run, sqlite3 *db, const char *verb, const unsigned char *checker) {
  memset(run, 0, sizeof *run);
  run->db = db;
  run->verb = verb;
  run->checker = checker;
  run->fault_kind = STORE_KIND_DB;
  run->named = sqlite3_str_new(db);
  run->repointed = sqlite3_str_new(db);
  run->fresh = sqlite3_str_new(db);
  sqlite3_str_appendchar(run->named, 1, '[');
  sqlite3_str_appendchar(run->repointed, 1, '[');
  sqlite3_str_appendchar(run->fresh, 1, '[');
}

/* OK: the txlog row, then COMMIT. A failure: ROLLBACK. Then the counts line
   or the one fault line on OUT, and the strings of RUN are freed. Gives 0
   after a COMMIT, else 1. */
static int store_run_end(StoreRun *run, int ok, FILE *out) {
  ok = ok && store_txlog(run);
  ok = ok && store_exec(run, "COMMIT");
  if (!ok) sqlite3_exec(run->db, "ROLLBACK", NULL, NULL, NULL);
  if (ok) fprintf(out, "%s\n", run->counts);
  if (!ok && !run->printed) store_print_fault(run, out);
  if (run->named != NULL) sqlite3_free(sqlite3_str_finish(run->named));
  if (run->repointed != NULL) sqlite3_free(sqlite3_str_finish(run->repointed));
  if (run->fresh != NULL) sqlite3_free(sqlite3_str_finish(run->fresh));
  sqlite3_free(run->counts);
  run->counts = NULL;
  return ok ? 0 : 1;
}

/* The update rule of S3 U8. "Outside" is a program name that is not a
   program definition of the file Machine. C0 is the set of the repointed
   names of the file, D the set of their outside dependents through refs
   and unfolds, R the part of D that gets a checker call, H the rest of D
   (a rehash with no checker call). */

/* One member of C0 or D, or one row of a query: the first name of the old
   hash, the old hash and, when DONE is 1, the final hash. */
typedef struct {
  unsigned char old[TREE_HASH_BYTES];
  unsigned char now[TREE_HASH_BYTES];
  char *name;
  int recheck; /* a member of R */
  int done;
} StoreDep;

typedef struct {
  StoreDep *items;
  uint32_t count;
  uint32_t cap;
} StoreDeps;

/* A list of 32-byte hashes with no repeats. */
typedef struct {
  unsigned char *hashes;
  uint32_t count;
  uint32_t cap;
} StoreSet;

typedef struct {
  StoreDeps c0;
  StoreDeps d;
  StoreSet keep; /* the export list of the re-check */
} StorePlan;

#define STORE_EDGES "(SELECT from_hash, to_hash FROM refs UNION SELECT from_hash, to_hash FROM unfolds)"

/* Each text gives the rows (hash, name or NULL) for the hash ?1; ?2 is the
   namespace. DIRECT: the named definitions with a refs or an unfolds row to
   ?1. UPDATE: the closure of DIRECT, stepping only through named hashes
   (STORE_DEPENDENTS_SQL reads refs only and stays the text of query). */
static const char STORE_DIRECT_SQL[] =
  "SELECT n.hash, n.name FROM names n WHERE n.namespace = ?2 AND n.hash IN (SELECT e.from_hash FROM " STORE_EDGES " e WHERE e.to_hash = ?1) ORDER BY n.name";
static const char STORE_UPDATE_SQL[] =
  "WITH RECURSIVE dep(h) AS (SELECT e.from_hash FROM " STORE_EDGES " e JOIN names n ON n.hash = e.from_hash WHERE e.to_hash = ?1"
  " UNION SELECT e.from_hash FROM " STORE_EDGES " e JOIN dep ON e.to_hash = dep.h JOIN names n ON n.hash = e.from_hash)"
  " SELECT n.hash, n.name FROM names n JOIN dep ON n.hash = dep.h WHERE n.namespace = ?2 ORDER BY n.name";
static const char STORE_REFS_SQL[] = "SELECT to_hash, NULL FROM refs WHERE from_hash = ?1";
static const char STORE_UNFOLDS_SQL[] = "SELECT to_hash, NULL FROM unfolds WHERE from_hash = ?1";
static const char STORE_NAME_SQL[] = "SELECT hash, name FROM names WHERE hash = ?1 AND namespace = ?2 ORDER BY name LIMIT 1";
static const char STORE_TYPE_SQL[] = "SELECT type_hash FROM defs WHERE hash = ?1 AND kind = 'term'";

static StoreDep *store_dep_find(const StoreDeps *l, const unsigned char *old) {
  uint32_t i;
  for (i = 0; i < l->count; i++)
    if (memcmp(l->items[i].old, old, TREE_HASH_BYTES) == 0) return &l->items[i];
  return NULL;
}

/* Appends OLD with NAME. Gives the item, or NULL when there is no memory. */
static StoreDep *store_dep_push(StoreDeps *l, const unsigned char *old, const char *name) {
  StoreDep *hit;
  if (l->count == l->cap) {
    uint32_t cap = l->cap == 0 ? 8u : l->cap * 2u;
    StoreDep *grown = realloc(l->items, (size_t)cap * sizeof *grown);
    if (grown == NULL) return NULL;
    l->items = grown;
    l->cap = cap;
  }
  hit = &l->items[l->count];
  memset(hit, 0, sizeof *hit);
  memcpy(hit->old, old, TREE_HASH_BYTES);
  hit->name = sqlite3_mprintf("%s", name);
  if (hit->name == NULL) return NULL;
  l->count++;
  return hit;
}

/* Adds OLD with NAME once (the first name stays). Gives the item, or NULL
   when there is no memory. */
static StoreDep *store_dep_add(StoreDeps *l, const unsigned char *old, const char *name) {
  StoreDep *hit = store_dep_find(l, old);
  return hit != NULL ? hit : store_dep_push(l, old, name);
}

static void store_deps_free(StoreDeps *l) {
  uint32_t i;
  for (i = 0; i < l->count; i++)
    sqlite3_free(l->items[i].name);
  free(l->items);
  memset(l, 0, sizeof *l);
}

/* Adds HASH to S once. Gives 0 when there is no memory. */
static int store_set_add(StoreSet *s, const unsigned char *hash) {
  uint32_t i;
  int seen = 0;
  for (i = 0; i < s->count && !seen; i++)
    seen = memcmp(s->hashes + (size_t)i * TREE_HASH_BYTES, hash, TREE_HASH_BYTES) == 0;
  if (seen) return 1;
  if (s->count == s->cap) {
    uint32_t cap = s->cap == 0 ? 8u : s->cap * 2u;
    unsigned char *grown = realloc(s->hashes, (size_t)cap * TREE_HASH_BYTES);
    if (grown == NULL) return 0;
    s->hashes = grown;
    s->cap = cap;
  }
  memcpy(s->hashes + (size_t)s->count * TREE_HASH_BYTES, hash, TREE_HASH_BYTES);
  s->count++;
  return 1;
}

/* Runs SQL with ?1 = HASH and, when the text has it, ?2 = the namespace.
   ROWS (empty at the call) gets one item for each hash of column 0, with
   the name of column 1 ("" for NULL). Gives 1, or 0 after a "db" fault. */
static int store_rows(StoreRun *run, const char *sql, const unsigned char *hash, StoreDeps *rows) {
  sqlite3_stmt *st = NULL;
  int ok = sqlite3_prepare_v2(run->db, sql, -1, &st, NULL) == SQLITE_OK
      && sqlite3_bind_blob(st, 1, hash, (int)TREE_HASH_BYTES, SQLITE_STATIC) == SQLITE_OK
      && (sqlite3_bind_parameter_count(st) < 2 || sqlite3_bind_text(st, 2, STORE_NAMESPACE, -1, SQLITE_STATIC) == SQLITE_OK);
  int rc = ok ? sqlite3_step(st) : SQLITE_ERROR;
  int grown = 1;
  memset(rows, 0, sizeof *rows);
  while (ok && grown && rc == SQLITE_ROW) {
    const void *h = sqlite3_column_blob(st, 0);
    const unsigned char *text = sqlite3_column_text(st, 1);
    ok = h != NULL && sqlite3_column_bytes(st, 0) == (int)TREE_HASH_BYTES;
    grown = !ok || store_dep_push(rows, h, text == NULL ? "" : (const char *)text) != NULL;
    rc = sqlite3_step(st);
  }
  sqlite3_finalize(st);
  if (!grown) return store_db_fault(run, SQLITE_NOMEM, hash, "");
  return ok && rc == SQLITE_DONE ? 1 : store_db_fault(run, ok ? sqlite3_errcode(run->db) : SQLITE_CORRUPT, hash, "");
}

/* TEXT gets "type change with dependents:" and the names of ROWS that are
   outside M and, when D is not NULL, members of H (in D, no checker call).
   Gives the count of the names. */
static unsigned store_outside_text(const Machine *m, const StoreDeps *rows, const StoreDeps *d, char text[STORE_TEXT_BYTES]) {
  size_t used = (size_t)snprintf(text, STORE_TEXT_BYTES, "type change with dependents:");
  unsigned count = 0;
  uint32_t k;
  for (k = 0; k < rows->count; k++) {
    const StoreDep *in_d = d == NULL ? NULL : store_dep_find(d, rows->items[k].old);
    if (store_in_machine(m, rows->items[k].name) || (d != NULL && (in_d == NULL || in_d->recheck))) continue;
    count++;
    if (used < STORE_TEXT_BYTES) used += (size_t)snprintf(text + used, STORE_TEXT_BYTES - used, " %s", rows->items[k].name);
  }
  return count;
}

/* Step 1 to step 3 for program definition I of the file Machine M. A name
   that points at another hash OLD is one member of C0. A new type with a
   direct outside dependent refuses the add. The outside dependents of OLD
   go into D; when definition I is law-only they are members of R, because a
   dependent can read that flag with no unfold (U8 build notes 7.5). Only
   SELECTs run. */
static int store_scan_one(StoreRun *run, Machine *m, const P2Params *p, const TreeRefs *refs, unsigned char *hashes, unsigned char *known, StorePlan *plan, uint32_t i) {
  const char *name = m->defs[i].name;
  const unsigned char *hash = hashes + (size_t)i * TREE_HASH_BYTES;
  unsigned char old[TREE_HASH_BYTES];
  unsigned char old_type[TREE_HASH_BYTES];
  char text[STORE_TEXT_BYTES];
  StoreDeps rows;
  StoreDep *dep;
  StoreDef d;
  StoreArg a[2];
  uint32_t k;
  int rc;
  int ok = store_hash_def(&d, m, p, refs, hashes, known, i) ? 1 : store_fault(run, STORE_KIND_DEFINITION, NULL, name, "no canonical bytes");
  tree_buf_free(&d.term);
  tree_buf_free(&d.type);
  if (!ok) return 0;
  a[0] = store_text(STORE_NAMESPACE);
  a[1] = store_text(name);
  rc = store_step(run->db, "SELECT hash FROM names WHERE namespace = ?1 AND name = ?2", a, 2, old);
  if (rc == SQLITE_DONE) return 1;
  if (rc != SQLITE_ROW) return store_db_fault(run, rc == SQLITE_MISMATCH ? SQLITE_CORRUPT : rc, hash, name);
  if (memcmp(old, hash, TREE_HASH_BYTES) == 0) return 1;
  a[0] = store_blob(old, TREE_HASH_BYTES);
  rc = store_step(run->db, STORE_TYPE_SQL, a, 1, old_type);
  if (rc != SQLITE_ROW) return store_db_fault(run, rc == SQLITE_DONE || rc == SQLITE_MISMATCH ? SQLITE_CORRUPT : rc, old, name);
  if (store_dep_add(&plan->c0, old, name) == NULL) return store_db_fault(run, SQLITE_NOMEM, hash, name);
  memset(&rows, 0, sizeof rows);
  ok = memcmp(old_type, d.type_hash, TREE_HASH_BYTES) == 0 || store_rows(run, STORE_DIRECT_SQL, old, &rows);
  ok = ok && (store_outside_text(m, &rows, NULL, text) == 0 || store_fault(run, STORE_KIND_TYPE, hash, name, text));
  store_deps_free(&rows);
  ok = ok && store_rows(run, STORE_UPDATE_SQL, old, &rows);
  for (k = 0; ok && k < rows.count; k++) {
    if (store_in_machine(m, rows.items[k].name)) continue;
    dep = store_dep_add(&plan->d, rows.items[k].old, rows.items[k].name);
    if (dep == NULL) return store_db_fault(run, SQLITE_NOMEM, hash, name);
    dep->recheck = dep->recheck || m->defs[i].law_only == 1;
  }
  store_deps_free(&rows);
  return ok;
}

/* Step 4: a member of D with an unfolds row into C0 or D is a member of R.
   Then R grows by each member of D that a member of R refers to (the
   merged check needs its text). */
static int store_classify(StoreRun *run, StorePlan *plan) {
  StoreDeps rows;
  uint32_t i;
  uint32_t k;
  int ok = 1;
  int grew = 1;
  int now;
  /* S3 U9: a rehash keeps the checks row, so a member of D with no row for
     the checker hash of this run gets a checker call (a member of R). */
  for (i = 0; ok && i < plan->d.count; i++) {
    now = 1;
    ok = plan->d.items[i].recheck || store_checked(run, plan->d.items[i].old, &now);
    plan->d.items[i].recheck = plan->d.items[i].recheck || !now;
  }
  for (i = 0; ok && i < plan->d.count; i++) {
    ok = store_rows(run, STORE_UNFOLDS_SQL, plan->d.items[i].old, &rows);
    for (k = 0; ok && k < rows.count; k++)
      plan->d.items[i].recheck = plan->d.items[i].recheck || store_dep_find(&plan->c0, rows.items[k].old) != NULL || store_dep_find(&plan->d, rows.items[k].old) != NULL;
    store_deps_free(&rows);
  }
  while (ok && grew) {
    grew = 0;
    for (i = 0; ok && i < plan->d.count; i++) {
      if (!plan->d.items[i].recheck) continue;
      ok = store_rows(run, STORE_REFS_SQL, plan->d.items[i].old, &rows);
      for (k = 0; ok && k < rows.count; k++) {
        StoreDep *t = store_dep_find(&plan->d, rows.items[k].old);
        if (t == NULL || t->recheck) continue;
        t->recheck = 1;
        grew = 1;
      }
      store_deps_free(&rows);
    }
  }
  return ok;
}

/* Step 5: KEEP gets R and the stored definitions that R reaches through
   refs and that the file does not give (the context definitions; their
   hash does not change). */
static int store_keep(StoreRun *run, const Machine *m, StorePlan *plan) {
  StoreDeps rows;
  StoreDeps named;
  uint32_t i;
  uint32_t k;
  int ok = 1;
  for (i = 0; ok && i < plan->d.count; i++)
    ok = !plan->d.items[i].recheck || store_set_add(&plan->keep, plan->d.items[i].old) || store_db_fault(run, SQLITE_NOMEM, NULL, "");
  for (i = 0; ok && i < plan->keep.count; i++) {
    ok = store_rows(run, STORE_REFS_SQL, plan->keep.hashes + (size_t)i * TREE_HASH_BYTES, &rows);
    for (k = 0; ok && k < rows.count; k++) {
      ok = store_rows(run, STORE_NAME_SQL, rows.items[k].old, &named);
      ok = ok && (named.count == 0 || store_in_machine(m, named.items[0].name) || store_set_add(&plan->keep, rows.items[k].old) || store_db_fault(run, SQLITE_NOMEM, NULL, ""));
      store_deps_free(&named);
    }
    store_deps_free(&rows);
  }
  return ok;
}

/* Step 5: the one hook call for the keep list. No hook, or a NULL result
   with no printed line, gives the fault of the first member of R. */
static Machine *store_recheck(StoreRun *run, const StorePlan *plan, Machine *m, StoreRecheck recheck, void *ctx, FILE *out) {
  const StoreDep *first = NULL;
  Machine *stored;
  uint32_t i;
  for (i = 0; i < plan->d.count && first == NULL; i++)
    first = plan->d.items[i].recheck ? &plan->d.items[i] : NULL;
  if (recheck == NULL) {
    store_fault(run, STORE_KIND_TYPE, first == NULL ? NULL : first->old, first == NULL ? "" : first->name, "repoint with dependents");
    return NULL;
  }
  stored = recheck(ctx, run->db, m, plan->keep.hashes, plan->keep.count, out, &run->printed);
  if (stored == NULL) store_fault(run, STORE_KIND_DEFINITION, NULL, first == NULL ? "" : first->name, "re-check failed");
  return stored;
}

/* The final hash of each item of L (ALL is 0: each member of R, and the
   rechecked count grows): the hash of the program definition of STORED with
   its name. */
static int store_finals(StoreRun *run, const Machine *stored, const unsigned char *hashes, StoreDeps *l, int all) {
  uint32_t i;
  uint32_t j;
  int ok = 1;
  for (i = 0; ok && i < l->count; i++) {
    StoreDep *dep = &l->items[i];
    if (!all && !dep->recheck) continue;
    for (j = 0; j < stored->def_count && !dep->done; j++) {
      if (stored->defs[j].origin != ORIGIN_PROGRAM || strcmp(stored->defs[j].name, dep->name) != 0) continue;
      memcpy(dep->now, hashes + (size_t)j * TREE_HASH_BYTES, TREE_HASH_BYTES);
      dep->done = 1;
    }
    run->rechecked += all ? 0u : 1u;
    ok = dep->done || store_fault(run, STORE_KIND_DEFINITION, dep->old, dep->name, "re-check lost a definition");
  }
  return ok;
}

/* Step 6, type channel: a member of R with a new type and a direct outside
   dependent in H refuses the add, because H gets no checker call. */
static int store_type_channel(StoreRun *run, const Machine *m, StorePlan *plan) {
  unsigned char old_type[TREE_HASH_BYTES];
  unsigned char new_type[TREE_HASH_BYTES];
  char text[STORE_TEXT_BYTES];
  StoreDeps rows;
  StoreArg a;
  uint32_t i;
  int ok = 1;
  for (i = 0; ok && i < plan->d.count; i++) {
    StoreDep *dep = &plan->d.items[i];
    if (!dep->recheck || memcmp(dep->old, dep->now, TREE_HASH_BYTES) == 0) continue;
    a = store_blob(dep->old, TREE_HASH_BYTES);
    ok = store_step(run->db, STORE_TYPE_SQL, &a, 1, old_type) == SQLITE_ROW;
    a = store_blob(dep->now, TREE_HASH_BYTES);
    ok = ok && store_step(run->db, STORE_TYPE_SQL, &a, 1, new_type) == SQLITE_ROW;
    if (!ok) return store_db_fault(run, SQLITE_CORRUPT, dep->old, dep->name);
    if (memcmp(old_type, new_type, TREE_HASH_BYTES) == 0) continue;
    ok = store_rows(run, STORE_DIRECT_SQL, dep->old, &rows);
    ok = ok && (store_outside_text(m, &rows, &plan->d, text) == 0 || store_fault(run, STORE_KIND_TYPE, dep->now, dep->name, text));
    store_deps_free(&rows);
  }
  return ok;
}

/* The final hash of the ref target T: the mapped hash for a member of C0 or
   D, else T. Gives NULL when the member has no final hash yet. */
static const unsigned char *store_final(const StorePlan *plan, const unsigned char *t) {
  const StoreDep *dep = store_dep_find(&plan->c0, t);
  if (dep == NULL) dep = store_dep_find(&plan->d, t);
  if (dep == NULL) return t;
  return dep->done ? dep->now : NULL;
}

/* The term bytes (malloc; the caller frees them) and the type hash of the
   'term' row HASH. Gives 1, or 0 after a "db" fault. */
static int store_load_term(StoreRun *run, const unsigned char *hash, const char *name, unsigned char **bytes, size_t *len, unsigned char type_hash[TREE_HASH_BYTES]) {
  sqlite3_stmt *st = NULL;
  int ok = sqlite3_prepare_v2(run->db, "SELECT tree, type_hash FROM defs WHERE hash = ?1 AND kind = 'term'", -1, &st, NULL) == SQLITE_OK
      && sqlite3_bind_blob(st, 1, hash, (int)TREE_HASH_BYTES, SQLITE_STATIC) == SQLITE_OK
      && sqlite3_step(st) == SQLITE_ROW
      && sqlite3_column_bytes(st, 1) == (int)TREE_HASH_BYTES;
  *len = ok ? (size_t)sqlite3_column_bytes(st, 0) : 0;
  *bytes = ok ? malloc(*len + 1u) : NULL;
  ok = ok && *bytes != NULL;
  if (ok && *len != 0) memcpy(*bytes, sqlite3_column_blob(st, 0), *len);
  if (ok) memcpy(type_hash, sqlite3_column_blob(st, 1), TREE_HASH_BYTES);
  sqlite3_finalize(st);
  return ok ? 1 : store_db_fault(run, SQLITE_CORRUPT, hash, name);
}

/* Step 7, the rows of a member DEP of H with a mapped ref: a defs row for
   TERM at the same type, the refs rows with the final targets, the unfolds
   and checks rows of the old hash (same checker_hash and verdict), and
   each names row of the old hash moves. No checker call. */
static int store_rehash_write(StoreRun *run, const P2Params *p, const StorePlan *plan, StoreDep *dep, const StoreDeps *targets, const TreeBuf *term, const unsigned char *type_hash) {
  static const char *const copy[3] = {
    "INSERT OR IGNORE INTO unfolds (from_hash, to_hash) SELECT ?2, to_hash FROM unfolds WHERE from_hash = ?1",
    "INSERT OR IGNORE INTO checks (hash, checker_hash, kind, verdict, cost) SELECT ?2, checker_hash, kind, verdict, cost FROM checks WHERE hash = ?1",
    "UPDATE names SET hash = ?2 WHERE hash = ?1"
  };
  unsigned char now[TREE_HASH_BYTES];
  StoreArg a[2];
  uint32_t k;
  int rc = SQLITE_DONE;
  int ok = store_def_hash(now, p, term, type_hash) || store_db_fault(run, SQLITE_NOMEM, dep->old, dep->name);
  ok = ok && store_insert_def(run, now, "term", term, type_hash, dep->name);
  for (k = 0; ok && k < targets->count; k++)
    ok = store_ref(run, now, store_final(plan, targets->items[k].old), dep->name);
  a[0] = store_blob(dep->old, TREE_HASH_BYTES);
  a[1] = store_blob(now, TREE_HASH_BYTES);
  for (k = 0; ok && k < 3u && rc == SQLITE_DONE; k++)
    rc = store_step(run->db, copy[k], a, 2, NULL);
  if (!ok) return 0;
  if (rc != SQLITE_DONE) return store_db_fault(run, rc, dep->old, dep->name);
  memcpy(dep->now, now, TREE_HASH_BYTES);
  store_name_item(run->named, dep->name);
  run->rehashed++;
  return 1;
}

/* Step 7 for one member DEP of H; each of its refs TARGETS has a final
   hash. A member with no mapped ref keeps its hash and is not counted. */
static int store_rehash_one(StoreRun *run, const P2Params *p, const StorePlan *plan, StoreDep *dep, const StoreDeps *targets) {
  unsigned char type_hash[TREE_HASH_BYTES];
  unsigned char *olds = malloc(((size_t)targets->count + 1u) * TREE_HASH_BYTES);
  unsigned char *news = malloc(((size_t)targets->count + 1u) * TREE_HASH_BYTES);
  unsigned char *bytes = NULL;
  TreeBuf term;
  size_t len = 0;
  size_t pairs = 0;
  size_t hits = 0;
  uint32_t k;
  int ok = olds != NULL && news != NULL ? 1 : store_db_fault(run, SQLITE_NOMEM, dep->old, dep->name);
  tree_buf_init(&term);
  for (k = 0; ok && k < targets->count; k++) {
    const unsigned char *to = store_final(plan, targets->items[k].old);
    if (memcmp(to, targets->items[k].old, TREE_HASH_BYTES) == 0) continue;
    memcpy(olds + pairs * TREE_HASH_BYTES, targets->items[k].old, TREE_HASH_BYTES);
    memcpy(news + pairs * TREE_HASH_BYTES, to, TREE_HASH_BYTES);
    pairs++;
  }
  ok = ok && store_load_term(run, dep->old, dep->name, &bytes, &len, type_hash);
  ok = ok && (pairs == 0 || tree_map_refs(&term, bytes, len, olds, news, pairs, &hits) || store_db_fault(run, SQLITE_CORRUPT, dep->old, dep->name));
  memcpy(dep->now, dep->old, TREE_HASH_BYTES);
  dep->done = 1;
  ok = ok && (hits == 0 || store_rehash_write(run, p, plan, dep, targets, &term, type_hash));
  tree_buf_free(&term);
  free(bytes);
  free(olds);
  free(news);
  return ok;
}

/* Step 7: rehashes H in dependency order. A member is ready when each of
   its refs targets in C0 or D has its final hash. */
static int store_rehash(StoreRun *run, const P2Params *p, StorePlan *plan) {
  StoreDeps rows;
  uint32_t i;
  uint32_t k;
  int ok = 1;
  int moved = 1;
  int ready;
  while (ok && moved) {
    moved = 0;
    for (i = 0; ok && i < plan->d.count; i++) {
      if (plan->d.items[i].done) continue;
      ok = store_rows(run, STORE_REFS_SQL, plan->d.items[i].old, &rows);
      ready = ok;
      for (k = 0; ready && k < rows.count; k++)
        ready = store_final(plan, rows.items[k].old) != NULL;
      ok = ok && (!ready || store_rehash_one(run, p, plan, &plan->d.items[i], &rows));
      moved = moved || ready;
      store_deps_free(&rows);
    }
  }
  for (i = 0; ok && i < plan->d.count; i++)
    ok = plan->d.items[i].done || store_db_fault(run, SQLITE_CORRUPT, plan->d.items[i].old, plan->d.items[i].name);
  return ok;
}

int store_add(sqlite3 *db, Machine *m, const unsigned char checker_hash[TREE_HASH_BYTES], StoreRecheck recheck, void *ctx, FILE *out) {
  unsigned char *hashes = NULL;
  unsigned char *known = NULL;
  unsigned char *used = NULL;
  Machine *stored = m;
  StorePlan plan;
  StoreRun run;
  P2Params p;
  TreeRefs refs;
  uint32_t i;
  int ok;
  int rc;
  memset(&plan, 0, sizeof plan);
  store_run_init(&run, db, "add", checker_hash);
  p2_params(&p);
  ok = store_slots(&run, m, &refs, &hashes, &known, &used);
  ok = ok && store_exec(&run, "BEGIN IMMEDIATE");
  for (i = 0; ok && i < m->def_count; i++)
    ok = m->defs[i].origin != ORIGIN_PROGRAM || store_scan_one(&run, m, &p, &refs, hashes, known, &plan, i);
  ok = ok && store_classify(&run, &plan);
  ok = ok && store_keep(&run, m, &plan);
  if (ok && plan.keep.count != 0) {
    stored = store_recheck(&run, &plan, m, recheck, ctx, out);
    ok = stored != NULL && store_slots(&run, stored, &refs, &hashes, &known, &used);
  }
  for (i = 0; ok && i < stored->def_count; i++)
    ok = stored->defs[i].origin != ORIGIN_PROGRAM || store_one(&run, stored, &p, &refs, hashes, known, used, i);
  ok = ok && store_finals(&run, stored, hashes, &plan.c0, 1);
  ok = ok && store_finals(&run, stored, hashes, &plan.d, 0);
  ok = ok && store_type_channel(&run, m, &plan);
  ok = ok && store_rehash(&run, &p, &plan);
  rc = store_run_end(&run, ok, out);
  store_deps_free(&plan.c0);
  store_deps_free(&plan.d);
  free(plan.keep.hashes);
  free(hashes);
  free(known);
  free(used);
  return rc;
}

/* HASH gets the hash of the program name NAME; FOUND gets 1 for a row and 0
   for no row. Gives 1, or 0 after a "db" fault (an SQLite error, or a stored
   hash that is not 32 bytes). */
static int store_name_hash(StoreRun *run, const char *name, unsigned char *hash, int *found) {
  StoreArg a[2];
  int rc;
  a[0] = store_text(STORE_NAMESPACE);
  a[1] = store_text(name);
  rc = store_step(run->db, "SELECT hash FROM names WHERE namespace = ?1 AND name = ?2", a, 2, hash);
  *found = rc == SQLITE_ROW;
  return rc == SQLITE_ROW || rc == SQLITE_DONE ? 1 : store_db_fault(run, rc == SQLITE_MISMATCH ? SQLITE_CORRUPT : rc, NULL, name);
}

/* Check a fixed probe, never a stored definition. The cost does not depend
   on database size. This shares the checker rules for core and domain names. */
static int store_surface_name(const char *name) {
  static const char prefix[] = "def ";
  static const char suffix[] = " : Unit := unit\n";
  Arena arena;
  Diag diag;
  TokenList tokens;
  DeclList decls;
  Machine machine;
  char *probe;
  size_t len = strlen(name);
  size_t probe_len;
  int ok;
  if (len > SOURCE_MAX_BYTES - sizeof prefix - sizeof suffix) return 0;
  arena_init(&arena, (size_t)1 << 30);
  diag_init(&diag);
  ok = lex_source(&arena, "<rename>", name, len, &tokens, &diag)
    && tokens.count == 2u && tokens.items[0].kind == TOK_IDENT
    && tokens.items[0].len == len;
  probe_len = sizeof prefix - 1u + len + sizeof suffix - 1u;
  probe = ok ? arena_alloc(&arena, probe_len + 1u) : NULL;
  ok = ok && probe != NULL;
  if (ok) {
    memcpy(probe, prefix, sizeof prefix - 1u);
    memcpy(probe + sizeof prefix - 1u, name, len);
    memcpy(probe + sizeof prefix - 1u + len, suffix, sizeof suffix);
    ok = front_load(&arena, "<rename>", probe, probe_len, &decls, &diag)
      && check_program(&arena, &decls, &machine, &diag, CHECK_GUEST);
  }
  arena_release(&arena);
  return ok;
}

int store_rename(sqlite3 *db, const char *old, const char *new_name, FILE *out) {
  unsigned char hash[TREE_HASH_BYTES];
  unsigned char other[TREE_HASH_BYTES];
  StoreArg a[3];
  StoreRun run;
  int found = 0;
  int taken = 0;
  int ok;
  store_run_init(&run, db, "rename", NULL);
  ok = store_surface_name(new_name)
    || store_fault(&run, STORE_KIND_DEFINITION, NULL, new_name, "invalid name");
  ok = ok && store_exec(&run, "BEGIN IMMEDIATE");
  ok = ok && store_name_hash(&run, old, hash, &found);
  ok = ok && (found || store_fault(&run, STORE_KIND_DEFINITION, NULL, old, "no name"));
  ok = ok && (strcmp(old, new_name) != 0 || store_fault(&run, STORE_KIND_DEFINITION, hash, new_name, "same name"));
  ok = ok && store_name_hash(&run, new_name, other, &taken);
  ok = ok && (!taken || store_fault(&run, STORE_KIND_DEFINITION, hash, new_name, "name taken"));
  if (ok) {
    int rc;
    a[0] = store_text(new_name);
    a[1] = store_text(STORE_NAMESPACE);
    a[2] = store_text(old);
    rc = store_step(db, "UPDATE names SET name = ?1 WHERE namespace = ?2 AND name = ?3", a, 3, NULL);
    ok = rc == SQLITE_DONE || store_db_fault(&run, rc, hash, new_name);
  }
  if (ok) {
    run.names = 1;
    store_name_item(run.named, old);
    store_name_item(run.named, new_name);
  }
  return store_run_end(&run, ok, out);
}
