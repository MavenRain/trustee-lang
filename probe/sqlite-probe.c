/* The SQLite amalgamation probe of slice S1. It tests the build of the
   engine with TinyCC and the schema draft of docs/PLAN.md section 3.
   Exit 0: PROBE OK. Exit 1: a step failed. Exit 2: usage. */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "sqlite3.h"

#define HASH_BYTES 32
#define TABLE_COUNT 5

static const char SCHEMA[] =
  "CREATE TABLE defs (hash BLOB PRIMARY KEY CHECK (typeof(hash) = 'blob' AND length(hash) = 32),"
  "  kind TEXT NOT NULL CHECK (kind IN ('term','type','test','contract','proof')),"
  "  tree BLOB NOT NULL,"
  "  type_hash BLOB CHECK (type_hash IS NULL OR"
  "    (typeof(type_hash) = 'blob' AND length(type_hash) = 32))) WITHOUT ROWID;"
  "CREATE TABLE refs (from_hash BLOB NOT NULL REFERENCES defs(hash),"
  "  to_hash BLOB NOT NULL REFERENCES defs(hash),"
  "  PRIMARY KEY (from_hash, to_hash)) WITHOUT ROWID;"
  "CREATE TABLE names (namespace TEXT NOT NULL, name TEXT NOT NULL,"
  "  hash BLOB NOT NULL REFERENCES defs(hash),"
  "  PRIMARY KEY (namespace, name)) WITHOUT ROWID;"
  "CREATE TABLE checks (hash BLOB NOT NULL REFERENCES defs(hash),"
  "  checker_hash BLOB NOT NULL CHECK (typeof(checker_hash) = 'blob' AND length(checker_hash) = 32),"
  "  kind TEXT NOT NULL CHECK (kind IN ('typed','test','contract','law')),"
  "  verdict TEXT NOT NULL, cost INTEGER NOT NULL,"
  "  PRIMARY KEY (hash, checker_hash, kind)) WITHOUT ROWID;"
  "CREATE TABLE txlog (id INTEGER PRIMARY KEY, repointed TEXT NOT NULL,"
  "  new_hashes TEXT NOT NULL, counts TEXT NOT NULL);"
  "CREATE INDEX defs_type ON defs(type_hash);";

static const char INSERT_DEF[] =
  "INSERT INTO defs (hash, kind, tree, type_hash) VALUES (?1, 'term', ?2, NULL)";
static const char SELECT_DEF[] =
  "SELECT kind, tree, type_hash FROM defs WHERE hash = ?1";
static const char COUNT_TABLES[] =
  "SELECT count(*) FROM sqlite_schema WHERE type = 'table'";

/* Fixed test bytes. They are not the hash of a definition. */
static const unsigned char HASH[HASH_BYTES] = {
  0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
  0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f,
  0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
  0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
};
static const unsigned char TREE[] = {0x74, 0x72, 0x75, 0x73, 0x74, 0x65, 0x65};
static const char KIND[] = "term";

static int fail(const char *step, const char *part, int rc) {
  printf("PROBE FAIL %s-%s %d\n", step, part, rc);
  return 1;
}

/* Gives 0 when rc is the wanted code. If not, it prints the failure and
   gives 1. */
static int need(const char *step, const char *part, int rc, int want) {
  return rc == want ? 0 : fail(step, part, rc);
}

static int same_bytes(const void *got, int got_bytes, const void *want, int want_bytes) {
  return got != NULL && got_bytes == want_bytes && memcmp(got, want, (size_t)want_bytes) == 0;
}

/* Inserts one defs row. `want` is the wanted result of the step. */
static int insert_def(sqlite3 *db, const char *step, int hash_bytes, int want) {
  sqlite3_stmt *stmt = NULL;
  int want_final = want == SQLITE_DONE ? SQLITE_OK : want;
  if (need(step, "prepare", sqlite3_prepare_v2(db, INSERT_DEF, -1, &stmt, NULL), SQLITE_OK)) return 1;
  if (need(step, "bind-hash", sqlite3_bind_blob(stmt, 1, HASH, hash_bytes, SQLITE_STATIC), SQLITE_OK)) return 1;
  if (need(step, "bind-tree", sqlite3_bind_blob(stmt, 2, TREE, (int)sizeof TREE, SQLITE_STATIC), SQLITE_OK)) return 1;
  if (need(step, "step", sqlite3_step(stmt), want)) return 1;
  return need(step, "finalize", sqlite3_finalize(stmt), want_final);
}

static int reject_constraint(sqlite3 *db, const char *step, const char *sql, int ext_code) {
  if (need(step, "insert", sqlite3_exec(db, sql, NULL, NULL, NULL), SQLITE_CONSTRAINT)) return 1;
  return need(step, "ext", sqlite3_extended_errcode(db), ext_code);
}

/* Reads the defs row back and compares each column. */
static int select_def(sqlite3 *db) {
  sqlite3_stmt *stmt = NULL;
  if (need("select", "prepare", sqlite3_prepare_v2(db, SELECT_DEF, -1, &stmt, NULL), SQLITE_OK)) return 1;
  if (need("select", "bind", sqlite3_bind_blob(stmt, 1, HASH, HASH_BYTES, SQLITE_STATIC), SQLITE_OK)) return 1;
  if (need("select", "step", sqlite3_step(stmt), SQLITE_ROW)) return 1;
  const unsigned char *kind = sqlite3_column_text(stmt, 0);
  int kind_bytes = sqlite3_column_bytes(stmt, 0);
  const void *tree = sqlite3_column_blob(stmt, 1);
  int tree_bytes = sqlite3_column_bytes(stmt, 1);
  if (need("select", "kind", same_bytes(kind, kind_bytes, KIND, (int)strlen(KIND)), 1)) return 1;
  if (need("select", "tree", same_bytes(tree, tree_bytes, TREE, (int)sizeof TREE), 1)) return 1;
  if (need("select", "type-hash", sqlite3_column_type(stmt, 2), SQLITE_NULL)) return 1;
  if (need("select", "end", sqlite3_step(stmt), SQLITE_DONE)) return 1;
  return need("select", "finalize", sqlite3_finalize(stmt), SQLITE_OK);
}

/* Runs a query that gives one row with one integer. */
static int query_int(sqlite3 *db, const char *step, const char *sql, int *out) {
  sqlite3_stmt *stmt = NULL;
  if (need(step, "prepare", sqlite3_prepare_v2(db, sql, -1, &stmt, NULL), SQLITE_OK)) return 1;
  if (need(step, "step", sqlite3_step(stmt), SQLITE_ROW)) return 1;
  *out = sqlite3_column_int(stmt, 0);
  if (need(step, "end", sqlite3_step(stmt), SQLITE_DONE)) return 1;
  return need(step, "finalize", sqlite3_finalize(stmt), SQLITE_OK);
}

static int probe(const char *path) {
  sqlite3 *db = NULL;
  int tables = 0;
  int defs = 0;
  int foreign_keys = 0;
  if (need("version", "header", strcmp(sqlite3_libversion(), SQLITE_VERSION), 0)) return 1;
  if (strcmp(path, ":memory:") == 0) return fail("create", "file", EINVAL);
  /* Reserve a new file before asking SQLite to open it. */
  int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0) return fail("create", "file", errno);
  if (close(fd) != 0) return fail("close", "file", errno);
  if (need("open", "db", sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL), SQLITE_OK)) return 1;
  if (need("pragma", "foreign-keys", sqlite3_exec(db, "PRAGMA foreign_keys = ON", NULL, NULL, NULL), SQLITE_OK)) return 1;
  if (need("schema", "exec", sqlite3_exec(db, SCHEMA, NULL, NULL, NULL), SQLITE_OK)) return 1;
  if (need("begin", "exec", sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL), SQLITE_OK)) return 1;
  if (insert_def(db, "insert", HASH_BYTES, SQLITE_DONE)) return 1;
  if (need("commit", "exec", sqlite3_exec(db, "COMMIT", NULL, NULL, NULL), SQLITE_OK)) return 1;
  if (select_def(db)) return 1;
  /* The controls: CHECK refuses wrong hash types/lengths; FK refuses dangling refs. */
  if (insert_def(db, "control", HASH_BYTES - 1, SQLITE_CONSTRAINT)) return 1;
  if (reject_constraint(db, "text-hash",
      "INSERT INTO defs VALUES (printf('%032d', 0), 'term', x'', NULL)",
      SQLITE_CONSTRAINT_CHECK)) return 1;
  if (reject_constraint(db, "text-type-hash",
      "INSERT INTO defs VALUES (zeroblob(32), 'term', x'', printf('%032d', 0))",
      SQLITE_CONSTRAINT_CHECK)) return 1;
  if (reject_constraint(db, "fk-checks",
      "INSERT INTO checks VALUES (zeroblob(32), zeroblob(32), 'typed', 'ok', 0)",
      SQLITE_CONSTRAINT_FOREIGNKEY)) return 1;
  if (reject_constraint(db, "checker-hash-len",
      "INSERT INTO checks SELECT hash, zeroblob(31), 'typed', 'ok', 0 FROM defs",
      SQLITE_CONSTRAINT_CHECK)) return 1;
  if (need("checks", "insert",
      sqlite3_exec(db,
        "INSERT INTO checks SELECT hash, zeroblob(32), 'typed', 'ok', 1 FROM defs",
        NULL, NULL, NULL),
      SQLITE_OK)) return 1;
  if (query_int(db, "tables", COUNT_TABLES, &tables)) return 1;
  if (query_int(db, "defs", "SELECT count(*) FROM defs", &defs)) return 1;
  if (query_int(db, "foreign-keys", "PRAGMA foreign_keys", &foreign_keys)) return 1;
  if (need("tables", "count", tables, TABLE_COUNT)) return 1;
  if (need("defs", "count", defs, 1)) return 1;
  if (need("foreign-keys", "on", foreign_keys, 1)) return 1;
  if (need("close", "db", sqlite3_close(db), SQLITE_OK)) return 1;
  printf("PROBE OK sqlite %s tables %d defs %d foreign_keys %d\n", SQLITE_VERSION, tables, defs, foreign_keys);
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fputs("usage: sqlite-probe NEW_DB\n", stderr);
    return 2;
  }
  return probe(argv[1]);
}
