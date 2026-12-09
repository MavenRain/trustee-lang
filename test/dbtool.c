/* The test tool of the codebase database (S3 U2 to U9). Usage:
 *   dbtool kat          Poseidon2 permutation of (0, 1, 2): 3 lines of 64
 *                       lowercase hex digits.
 *   dbtool bytes HEX    p2_hash of the even-length hex bytes HEX: 1 line of
 *                       64 lowercase hex digits.
 *   dbtool open PATH    open or create PATH with db_open_fault; print table
 *                       count, defs_type index count, user_version and
 *                       foreign_keys (or `fault <Fault>` on error).
 *   dbtool fk PATH      verify foreign_keys 1, dangling ref refusal, 31-byte
 *                       defs hash CHECK refusal, and db_setup foreign_keys
 *                       read-back failure (or `fault <Fault>` on lock/error).
 *   dbtool hold PATH MS open PATH in write mode, run BEGIN IMMEDIATE, print
 *                       `held`, sleep MS milliseconds (0 to 60000), COMMIT
 *                       and print `released`.
 *   dbtool full PATH    open PATH, clamp PRAGMA max_page_count, insert a
 *                       large blob, and verify the Full fault.
 *   dbtool corrupt PATH create a user_version 2 file and a garbage file at
 *                       PATH and verify Corrupt faults on open.
 *   dbtool hash FILE    check FILE in guest mode and print `hash type_hash
 *                       name` for each program definition.
 *   dbtool hash-kit FILE
 *                       check FILE in kit mode and print `hash type_hash
 *                       name` for each program definition.
 *   dbtool dump PATH    open PATH read-only and print sorted defs, names,
 *                       refs, checks rows and the txlog count.
 *   dbtool steps FILE PATH
 *                       run the step commands in FILE on one connection to
 *                       PATH (checker HEX, calls, reject NAME, add FILE,
 *                       dump, same-dump, block-txlog, hold, release).
 *   dbtool print PATH NAME
 *                       open PATH read-only and print `def NAME : TYPE :=
 *                       BODY` for the named definition on stdout.
 *   dbtool rename PATH OLD NEW
 *                       open PATH for write, run store_rename, print its
 *                       JSON line then `changes N`.
 *   dbtool plan PATH    open PATH read-only and print each EXPLAIN QUERY PLAN
 *                       detail line of QUERY_SIG_SQL.
 *   dbtool live PATH    open PATH read-only and print sorted live names, defs,
 *                       refs and checks rows reachable from names via refs.
 *   dbtool keep PATH [HASH ...]
 *                       open PATH read-only and call export_text with the
 *                       listed keep hashes (all defs when none listed).
 *   dbtool unfolds PATH open PATH read-only and print sorted unfolds rows
 *                       as `FROM TO` (program name, or lowercase hex).
 *   dbtool map-refs PATH NAME OLD NEW
 *                       open PATH read-only, run tree_map_refs on the stored
 *                       term tree of NAME with OLD->NEW (or `-` to count
 *                       only), and print `hits N` and the new hex bytes.
 * A usage error gives exit 2. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "checker_hash.h"
#include "db/db.h"
#include "db/export.h"
#include "db/fr.h"
#include "db/poseidon2.h"
#include "db/query.h"
#include "db/store.h"
#include "db/tree.h"
#include "front/base.h"
#include "front/check.h"
#include "front/front.h"

/* Fixed test bytes for fk and check rows. */
static const unsigned char DBTOOL_FROM[DB_HASH_BYTES] = {0x01};
static const unsigned char DBTOOL_TO[DB_HASH_BYTES] = {0x02};

static void dbtool_hex_word(const unsigned char b[32]) {
  unsigned i;
  for (i = 0; i < 32u; i++)
    printf("%02x", b[i]);
}

static void dbtool_hex(const unsigned char b[32]) {
  dbtool_hex_word(b);
  putchar('\n');
}

static int dbtool_hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static int dbtool_kat(void) {
  P2Params p;
  Fe s[P2_WIDTH];
  unsigned char b[32];
  unsigned i;
  p2_params(&p);
  for (i = 0; i < P2_WIDTH; i++)
    fr_from_u64(&s[i], i);
  p2_perm(s, &p);
  for (i = 0; i < P2_WIDTH; i++) {
    fr_to_be32(b, &s[i]);
    dbtool_hex(b);
  }
  return 0;
}

static int dbtool_bytes(const char *hex) {
  size_t hlen = strlen(hex);
  size_t len;
  unsigned char *buf = NULL;
  unsigned char out[32];
  P2Params p;
  size_t i;
  if ((hlen & 1u) != 0u) {
    fprintf(stderr, "dbtool: bytes: odd hex length\n");
    return 2;
  }
  len = hlen / 2u;
  if (len > 0u) {
    buf = (unsigned char *)malloc(len);
    if (!buf) {
      fprintf(stderr, "dbtool: bytes: out of memory\n");
      return 1;
    }
    for (i = 0; i < len; i++) {
      int hi = dbtool_hex_nibble(hex[2u * i]);
      int lo = dbtool_hex_nibble(hex[2u * i + 1u]);
      if (hi < 0 || lo < 0) {
        free(buf);
        fprintf(stderr, "dbtool: bytes: bad hex digit\n");
        return 2;
      }
      buf[i] = (unsigned char)((hi << 4) | lo);
    }
  }
  p2_params(&p);
  p2_hash(out, &p, buf, len);
  dbtool_hex(out);
  free(buf);
  return 0;
}

static int dbtool_query_int(sqlite3 *db, const char *sql, int *out) {
  sqlite3_stmt *stmt = NULL;
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  if (rc != SQLITE_OK) return rc;
  rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    *out = sqlite3_column_int(stmt, 0);
    return sqlite3_finalize(stmt);
  }
  sqlite3_finalize(stmt);
  return rc == SQLITE_DONE ? SQLITE_ERROR : rc;
}

static int dbtool_open(const char *path) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  DbStatus status = db_open_fault(&db, path, DB_OPEN_WRITE, &fault);
  int tables = -1;
  int idx = -1;
  int ver = -1;
  int fk = -1;
  if (status != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  if (dbtool_query_int(db,
        "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%'",
        &tables) != SQLITE_OK ||
      dbtool_query_int(db,
        "SELECT count(*) FROM sqlite_master WHERE type = 'index' AND name = 'defs_type'",
        &idx) != SQLITE_OK ||
      dbtool_query_int(db, "PRAGMA user_version", &ver) != SQLITE_OK) {
    printf("fault %s\n", db_fault_text(db_fault(sqlite3_errcode(db))));
    db_close(db);
    return 1;
  }
  fk = db_foreign_keys(db);
  db_close(db);
  printf("open Ok tables %d defs_type %d user_version %d foreign_keys %d\n", tables, idx, ver, fk);
  return 0;
}

/* Runs SQL with two blobs (A of length ALEN, B of length BLEN). Gives
 * SQLITE_DONE, the extended error code of the step, or -1 on prepare/bind error. */
static int dbtool_insert(sqlite3 *db, const char *sql,
    const unsigned char *a, int alen, const unsigned char *b, int blen) {
  sqlite3_stmt *stmt = NULL;
  int rc;
  if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
  if (sqlite3_bind_blob(stmt, 1, a, alen, SQLITE_STATIC) != SQLITE_OK ||
      sqlite3_bind_blob(stmt, 2, b, blen, SQLITE_STATIC) != SQLITE_OK) {
    sqlite3_finalize(stmt);
    return -1;
  }
  rc = sqlite3_step(stmt);
  rc = rc == SQLITE_DONE ? SQLITE_DONE : sqlite3_extended_errcode(db);
  sqlite3_finalize(stmt);
  return rc;
}

/* Checks that db_setup detects foreign_keys staying 0: inside BEGIN,
 * PRAGMA foreign_keys = ON is a SQLite no-op and returns SQLITE_OK. */
static int dbtool_fk_readback(const char *path) {
  sqlite3 *raw = NULL;
  DbFault fault = DB_FAULT_OK;
  DbStatus st;
  if (sqlite3_open_v2(path, &raw, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
    sqlite3_close(raw);
    printf("fk-readback open-error\n");
    return 1;
  }
  if (sqlite3_exec(raw, "BEGIN", NULL, NULL, NULL) != SQLITE_OK) {
    sqlite3_close(raw);
    printf("fk-readback begin-error\n");
    return 1;
  }
  st = db_setup(raw, DB_OPEN_READ, &fault);
  sqlite3_exec(raw, "ROLLBACK", NULL, NULL, NULL);
  sqlite3_close(raw);
  if (st == DB_ERR_FK_OFF && fault == DB_FAULT_CORRUPT) {
    printf("fk-readback %s\n", db_fault_text(fault));
    return 0;
  }
  printf("fk-readback unexpected %s %s\n", db_status_text(st), db_fault_text(fault));
  return 1;
}

static int dbtool_fk(const char *path) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  DbStatus status = db_open_fault(&db, path, DB_OPEN_WRITE, &fault);
  int fk;
  int rc;
  if (status != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  fk = db_foreign_keys(db);
  rc = dbtool_insert(db,
    "INSERT OR IGNORE INTO defs (hash, kind, tree, type_hash) VALUES (?1, 'term', ?2, NULL)",
    DBTOOL_FROM, DB_HASH_BYTES, DBTOOL_FROM, DB_HASH_BYTES);
  if (rc != SQLITE_DONE) {
    printf("fault %s\n", db_fault_text(db_fault(rc)));
    db_close(db);
    return 1;
  }
  printf("foreign_keys %d\n", fk);
  rc = dbtool_insert(db,
    "INSERT INTO refs (from_hash, to_hash) VALUES (?1, ?2)",
    DBTOOL_FROM, DB_HASH_BYTES, DBTOOL_TO, DB_HASH_BYTES);
  if (rc != SQLITE_CONSTRAINT_FOREIGNKEY) {
    printf(rc == SQLITE_DONE ? "fk accepted\n" : "fk error %d\n", rc);
    db_close(db);
    return 1;
  }
  printf("fk refused\n");
  rc = dbtool_insert(db,
    "INSERT INTO defs (hash, kind, tree, type_hash) VALUES (?1, 'term', ?2, NULL)",
    DBTOOL_TO, DB_HASH_BYTES - 1, DBTOOL_TO, DB_HASH_BYTES);
  db_close(db);
  if (rc != SQLITE_CONSTRAINT_CHECK) {
    printf(rc == SQLITE_DONE ? "check31 accepted\n" : "check31 error %d\n", rc);
    return 1;
  }
  printf("check31 refused\n");
  return dbtool_fk_readback(path);
}

/* Holds the RESERVED lock of PATH for MS_TEXT milliseconds: other handles
 * can read, and a write waits DB_BUSY_MS, then gets SQLITE_BUSY. */
static int dbtool_hold(const char *path, const char *ms_text) {
  sqlite3 *db = NULL;
  char *end = NULL;
  long ms = strtol(ms_text, &end, 10);
  DbStatus status;
  int ok;
  if (end == ms_text || *end != '\0' || ms < 0 || ms > 60000) {
    fprintf(stderr, "dbtool: hold: MS '%s' is not 0 to 60000\n", ms_text);
    return 2;
  }
  status = db_open(&db, path, DB_OPEN_WRITE);
  if (status != DB_OK) {
    fprintf(stderr, "dbtool: %s: %s\n", path, db_status_text(status));
    return 1;
  }
  ok = sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK;
  if (ok) {
    printf("held\n");
    fflush(stdout);
    sqlite3_sleep((int)ms);
  }
  ok = ok && sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
  if (!ok) fprintf(stderr, "dbtool: hold: %s\n", sqlite3_errmsg(db));
  db_close(db);
  if (ok) printf("released\n");
  return ok ? 0 : 1;
}

static int dbtool_full(const char *path) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  DbStatus status = db_open_fault(&db, path, DB_OPEN_WRITE, &fault);
  int rc;
  if (status != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  rc = sqlite3_exec(db, "PRAGMA max_page_count = 1", NULL, NULL, NULL);
  if (rc != SQLITE_OK) {
    printf("full pragma %s\n", db_fault_text(db_fault(rc)));
    db_close(db);
    return 1;
  }
  rc = sqlite3_exec(db,
    "INSERT INTO defs (hash, kind, tree, type_hash) VALUES (zeroblob(32), 'term', zeroblob(65536), NULL)",
    NULL, NULL, NULL);
  fault = db_fault(rc);
  db_close(db);
  printf("full %s\n", db_fault_text(fault));
  return fault == DB_FAULT_FULL ? 0 : 1;
}

static int dbtool_corrupt(const char *path) {
  sqlite3 *raw = NULL;
  sqlite3 *db = NULL;
  DbFault fw = DB_FAULT_OK;
  DbFault fr = DB_FAULT_OK;
  DbFault fg = DB_FAULT_OK;
  DbStatus sw;
  DbStatus sr;
  DbStatus sg;
  FILE *fp;
  static const char garbage[] = "not a sqlite database\n";
  (void)remove(path);
  if (sqlite3_open_v2(path, &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL) != SQLITE_OK ||
      sqlite3_exec(raw, "PRAGMA user_version = 2", NULL, NULL, NULL) != SQLITE_OK) {
    sqlite3_close(raw);
    fprintf(stderr, "dbtool: corrupt: setup failed\n");
    return 1;
  }
  sqlite3_close(raw);
  sw = db_open_fault(&db, path, DB_OPEN_WRITE, &fw);
  if (db) db_close(db);
  db = NULL;
  sr = db_open_fault(&db, path, DB_OPEN_READ, &fr);
  if (db) db_close(db);
  db = NULL;
  printf("version2-write %s %s\n", sw == DB_ERR_VERSION ? "refused" : "bad", db_fault_text(fw));
  printf("version2-read %s %s\n", sr == DB_ERR_VERSION ? "refused" : "bad", db_fault_text(fr));
  fp = fopen(path, "wb");
  if (!fp || fwrite(garbage, 1u, sizeof(garbage) - 1u, fp) != sizeof(garbage) - 1u || fclose(fp) != 0) {
    if (fp) fclose(fp);
    fprintf(stderr, "dbtool: corrupt: garbage write failed\n");
    return 1;
  }
  sg = db_open_fault(&db, path, DB_OPEN_WRITE, &fg);
  if (db) db_close(db);
  printf("garbage %s %s\n", sg != DB_OK ? "refused" : "bad", db_fault_text(fg));
  return sw == DB_ERR_VERSION && fw == DB_FAULT_CORRUPT &&
         sr == DB_ERR_VERSION && fr == DB_FAULT_CORRUPT &&
         sg != DB_OK && fg == DB_FAULT_CORRUPT ? 0 : 1;
}

/* *OUT gets the bytes of PATH plus a NUL (at most SOURCE_MAX_BYTES). */
static int dbtool_read(const char *path, char **out, size_t *len) {
  FILE *f = fopen(path, "rb");
  char *text;
  size_t n;
  if (f == NULL) return 0;
  text = malloc(SOURCE_MAX_BYTES + 1u);
  if (text == NULL) {
    fclose(f);
    return 0;
  }
  n = fread(text, 1, SOURCE_MAX_BYTES + 1u, f);
  fclose(f);
  if (n > SOURCE_MAX_BYTES) {
    free(text);
    return 0;
  }
  text[n] = '\0';
  *out = text;
  *len = n;
  return 1;
}

/* Hashes the program definition I and prints `hash type_hash name` (the notary
   column order; the design text says `name hash type_hash`). */
static int dbtool_hash_def(Machine *m, const P2Params *p, const TreeRefs *refs, unsigned char *hashes, unsigned char *known, uint32_t i) {
  StoreDef d;
  int ok = store_hash_def(&d, m, p, refs, hashes, known, i);
  if (ok) {
    dbtool_hex_word(hashes + (size_t)i * TREE_HASH_BYTES);
    putchar(' ');
    dbtool_hex_word(d.type_hash);
    printf(" %s\n", m->defs[i].name);
  } else {
    fprintf(stderr, "dbtool: %s: no canonical bytes\n", m->defs[i].name);
  }
  tree_buf_free(&d.term);
  tree_buf_free(&d.type);
  return ok ? 0 : 1;
}

static int dbtool_hash_defs(Machine *m) {
  size_t slots = m->def_count == 0 ? 1u : (size_t)m->def_count;
  unsigned char *hashes = calloc(slots, TREE_HASH_BYTES);
  unsigned char *known = calloc(slots, 1);
  P2Params p;
  TreeRefs refs;
  uint32_t i;
  int rc = 0;
  if (hashes == NULL || known == NULL) {
    free(hashes);
    free(known);
    fprintf(stderr, "dbtool: out of memory\n");
    return 1;
  }
  p2_params(&p);
  refs.m = m;
  refs.hashes = hashes;
  refs.known = known;
  refs.used = NULL;
  for (i = 0; i < m->def_count && rc == 0; i++)
    if (m->defs[i].origin == ORIGIN_PROGRAM)
      rc = dbtool_hash_def(m, &p, &refs, hashes, known, i);
  free(hashes);
  free(known);
  return rc;
}

static int dbtool_hash(const char *path, CheckMode mode) {
  Arena arena;
  DeclList decls;
  Machine m;
  Diag diag;
  char *text = NULL;
  size_t len = 0;
  int rc = 1;
  if (!dbtool_read(path, &text, &len)) {
    fprintf(stderr, "dbtool: %s: cannot read\n", path);
    return 1;
  }
  arena_init(&arena, (size_t)128 << 20);
  diag_init(&diag);
  if (front_load(&arena, path, text, len, &decls, &diag) && check_program(&arena, &decls, &m, &diag, mode))
    rc = dbtool_hash_defs(&m);
  else
    diag_print(&diag, stderr);
  arena_release(&arena);
  free(text);
  return rc;
}

typedef struct {
  char *data;
  size_t len;
  size_t cap;
} DbToolBuf;

static int dbtool_buf_append(DbToolBuf *b, const char *text, size_t n) {
  if (n > b->cap - b->len) {
    size_t cap = b->cap == 0 ? 512u : b->cap;
    char *next;
    while (cap - b->len < n) {
      if (cap > ((size_t)-1) / 2u) return 0;
      cap *= 2u;
    }
    next = realloc(b->data, cap);
    if (next == NULL) return 0;
    b->data = next;
    b->cap = cap;
  }
  if (n > 0) memcpy(b->data + b->len, text, n);
  b->len += n;
  return 1;
}

static const char *dbtool_col_text(sqlite3_stmt *stmt, int col) {
  const unsigned char *s = sqlite3_column_text(stmt, col);
  return s != NULL ? (const char *)s : "";
}

static int dbtool_dump_query(sqlite3 *db, DbToolBuf *out, const char *sql, const char *tag, int mode) {
  sqlite3_stmt *stmt = NULL;
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  if (rc != SQLITE_OK) return 0;
  for (;;) {
    char line[512];
    int n = 0;
    rc = sqlite3_step(stmt);
    if (rc == SQLITE_DONE) break;
    if (rc != SQLITE_ROW) {
      sqlite3_finalize(stmt);
      return 0;
    }
    if (mode == 0) {
      n = snprintf(line, sizeof(line), "%s %s %s %d %s\n", tag,
        dbtool_col_text(stmt, 0), dbtool_col_text(stmt, 1),
        sqlite3_column_int(stmt, 2), dbtool_col_text(stmt, 3));
    } else if (mode == 1) {
      n = snprintf(line, sizeof(line), "%s %s %s %s\n", tag,
        dbtool_col_text(stmt, 0), dbtool_col_text(stmt, 1),
        dbtool_col_text(stmt, 2));
    } else if (mode == 2) {
      n = snprintf(line, sizeof(line), "%s %s %s\n", tag,
        dbtool_col_text(stmt, 0), dbtool_col_text(stmt, 1));
    } else {
      n = snprintf(line, sizeof(line), "%s %s %s %s %s\n", tag,
        dbtool_col_text(stmt, 0), dbtool_col_text(stmt, 1),
        dbtool_col_text(stmt, 2), dbtool_col_text(stmt, 3));
    }
    if (n < 0 || (size_t)n >= sizeof(line) || !dbtool_buf_append(out, line, (size_t)n)) {
      sqlite3_finalize(stmt);
      return 0;
    }
  }
  return sqlite3_finalize(stmt) == SQLITE_OK;
}

/* Collects sorted defs, names, refs and checks rows (without txlog). */
static int dbtool_dump_state(sqlite3 *db, DbToolBuf *out) {
  memset(out, 0, sizeof(*out));
  if (!dbtool_dump_query(db, out,
        "SELECT lower(hex(hash)), kind, length(tree), CASE WHEN type_hash IS NULL THEN '-' ELSE lower(hex(type_hash)) END FROM defs ORDER BY hash;",
        "def", 0))
    goto fail;
  if (!dbtool_dump_query(db, out,
        "SELECT namespace, name, lower(hex(hash)) FROM names ORDER BY namespace, name;",
        "name", 1))
    goto fail;
  if (!dbtool_dump_query(db, out,
        "SELECT lower(hex(from_hash)), lower(hex(to_hash)) FROM refs ORDER BY from_hash, to_hash;",
        "ref", 2))
    goto fail;
  if (!dbtool_dump_query(db, out,
        "SELECT lower(hex(hash)), lower(hex(checker_hash)), kind, verdict FROM checks ORDER BY hash, kind;",
        "check", 3))
    goto fail;
  return 1;
fail:
  free(out->data);
  memset(out, 0, sizeof(*out));
  return 0;
}

static int dbtool_dump_print(sqlite3 *db, DbToolBuf *state) {
  int ntx = -1;
  if (!dbtool_dump_state(db, state)) return 0;
  if (dbtool_query_int(db, "SELECT count(*) FROM txlog;", &ntx) != SQLITE_OK) {
    free(state->data);
    memset(state, 0, sizeof(*state));
    return 0;
  }
  if (state->len > 0) fwrite(state->data, 1, state->len, stdout);
  printf("txlog %d\n", ntx);
  return 1;
}

static int dbtool_dump(const char *path) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  DbStatus status = db_open_fault(&db, path, DB_OPEN_READ, &fault);
  DbToolBuf state;
  int ok;
  if (status != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  ok = dbtool_dump_print(db, &state);
  free(state.data);
  db_close(db);
  if (!ok) {
    fprintf(stderr, "dbtool: dump failed\n");
    return 1;
  }
  return 0;
}

static int dbtool_parse_hash(const char *hex, unsigned char out[DB_HASH_BYTES]) {
  size_t i;
  if (strlen(hex) != DB_HASH_BYTES * 2u) return 0;
  for (i = 0; i < DB_HASH_BYTES; i++) {
    int hi = dbtool_hex_nibble(hex[i * 2u]);
    int lo = dbtool_hex_nibble(hex[i * 2u + 1u]);
    if (hi < 0 || lo < 0) return 0;
    out[i] = (unsigned char)((hi << 4) | lo);
  }
  return 1;
}

typedef struct {
  Arena *arena;
  const char *path;
  const char *text;
  size_t len;
  unsigned *calls;
  const char *reject; /* "" or the name that the hook rejects (S3 U9) */
  Machine m2;
} DbToolRecheck;

/* 1 when the program name NAME has a names row whose hash is in KEEP. */
static int dbtool_keep_has(sqlite3 *db, const char *name, const unsigned char *keep, uint32_t keep_count) {
  sqlite3_stmt *st = NULL;
  int found = 0;
  uint32_t i;
  if (sqlite3_prepare_v2(db, "SELECT hash FROM names WHERE namespace = 'program' AND name = ?1", -1, &st, NULL) == SQLITE_OK &&
      sqlite3_bind_text(st, 1, name, -1, SQLITE_STATIC) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW &&
      sqlite3_column_bytes(st, 0) == DB_HASH_BYTES && sqlite3_column_blob(st, 0) != NULL) {
    const unsigned char *h = sqlite3_column_blob(st, 0);
    for (i = 0; i < keep_count && !found; i++)
      found = memcmp(h, keep + (size_t)i * DB_HASH_BYTES, DB_HASH_BYTES) == 0;
  }
  sqlite3_finalize(st);
  return found;
}

/* The StoreRecheck hook of the steps add (S3 U8, guest mode): counts the
   call, then checks the file text and the export text of KEEP as one
   program. */
static Machine *dbtool_recheck(void *ctx, sqlite3 *db, const Machine *m, const unsigned char *keep, uint32_t keep_count, FILE *out, int *printed) {
  DbToolRecheck *c = ctx;
  char *exported = NULL;
  size_t exported_len = 0;
  DeclList decls;
  Diag diag;
  char *joined;
  *c->calls += 1u;
  if (c->reject[0] != '\0' && dbtool_keep_has(db, c->reject, keep, keep_count)) return NULL;
  if (export_text(db, m, c->arena, keep, keep_count, &exported, &exported_len, out) != 0) {
    *printed = 1;
    return NULL;
  }
  joined = arena_alloc(c->arena, c->len + exported_len + 2u);
  if (joined == NULL) {
    free(exported);
    return NULL;
  }
  memcpy(joined, c->text, c->len);
  joined[c->len] = '\n';
  memcpy(joined + c->len + 1u, exported_len != 0 ? exported : "", exported_len);
  joined[c->len + 1u + exported_len] = '\0';
  free(exported);
  diag_init(&diag);
  return front_load(c->arena, c->path, joined, c->len + 1u + exported_len, &decls, &diag) && check_program(c->arena, &decls, &c->m2, &diag, CHECK_GUEST) ? &c->m2 : NULL;
}

static int dbtool_steps_add(sqlite3 *db, const unsigned char checker_hash[DB_HASH_BYTES], const char *path, unsigned *calls, const char *reject) {
  Arena arena;
  DeclList decls;
  Machine m;
  Diag diag;
  char *text = NULL;
  size_t len = 0;
  int rc;
  if (!dbtool_read(path, &text, &len)) {
    fprintf(stderr, "dbtool: %s: cannot read\n", path);
    return 2;
  }
  arena_init(&arena, (size_t)128 << 20);
  diag_init(&diag);
  if (!front_load(&arena, path, text, len, &decls, &diag) ||
      !check_program(&arena, &decls, &m, &diag, CHECK_GUEST)) {
    diag_print(&diag, stderr);
    store_fault_line(stdout, "add", NULL, diag.def, diag.code != NULL ? diag.code : "check", STORE_KIND_DEFINITION);
    rc = 1;
  } else {
    DbToolRecheck c;
    c.arena = &arena;
    c.path = path;
    c.text = text;
    c.len = len;
    c.calls = calls;
    c.reject = reject;
    rc = store_add(db, &m, checker_hash, dbtool_recheck, &c, stdout) == 0 ? 0 : 1;
  }
  arena_release(&arena);
  free(text);
  return rc;
}

#define DBTOOL_LIVE "WITH RECURSIVE live(h) AS (SELECT hash FROM names UNION SELECT r.to_hash FROM refs r JOIN live ON r.from_hash = live.h) "

/* The live rows of the database at PATH (S3 U8): each names row, then the
   defs, refs and checks rows of the hashes that the names reach through
   refs (a 'type' row is live when a live term has it). No unfolds rows: the
   unfold record depends on the check order (U8 build notes 7.7). */
static int dbtool_live(const char *path) {
  static const char *const sql[4] = {
    "SELECT 'name', namespace, name, lower(hex(hash)) FROM names ORDER BY namespace, name",
    DBTOOL_LIVE "SELECT 'def', lower(hex(d.hash)), d.kind, length(d.tree), coalesce(lower(hex(d.type_hash)), '-') FROM defs d WHERE d.hash IN (SELECT h FROM live) OR d.hash IN (SELECT t.type_hash FROM defs t JOIN live ON t.hash = live.h) ORDER BY d.hash",
    DBTOOL_LIVE "SELECT 'ref', lower(hex(from_hash)), lower(hex(to_hash)) FROM refs WHERE from_hash IN (SELECT h FROM live) ORDER BY from_hash, to_hash",
    DBTOOL_LIVE "SELECT 'check', lower(hex(hash)), lower(hex(checker_hash)), kind, verdict FROM checks WHERE hash IN (SELECT h FROM live) ORDER BY hash, kind"
  };
  sqlite3 *db = NULL;
  sqlite3_stmt *st = NULL;
  int rc = sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, NULL);
  unsigned k;
  int c;
  for (k = 0; k < 4u && rc == SQLITE_OK; k++) {
    rc = sqlite3_prepare_v2(db, sql[k], -1, &st, NULL);
    rc = rc == SQLITE_OK ? sqlite3_step(st) : rc;
    while (rc == SQLITE_ROW) {
      for (c = 0; c < sqlite3_column_count(st); c++)
        printf("%s%s", c == 0 ? "" : " ", dbtool_col_text(st, c));
      putchar('\n');
      rc = sqlite3_step(st);
    }
    rc = rc == SQLITE_DONE ? SQLITE_OK : rc;
    sqlite3_finalize(st);
    st = NULL;
  }
  sqlite3_close(db);
  if (rc != SQLITE_OK) fprintf(stderr, "dbtool: %s: live failed\n", path);
  return rc == SQLITE_OK ? 0 : 1;
}

static int dbtool_steps(const char *steps_path, const char *db_path) {
  unsigned calls = 0;
  char reject[64] = "";
  sqlite3 *db = NULL;
  sqlite3 *holder = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  DbStatus status;
  char *script = NULL;
  size_t script_len = 0;
  unsigned char checker_hash[DB_HASH_BYTES];
  DbToolBuf last_dump;
  int has_last = 0;
  int rc = 0;
  char *p;

  memset(&last_dump, 0, sizeof(last_dump));
  memcpy(checker_hash, CHECKER_HASH, DB_HASH_BYTES);
  if (!dbtool_read(steps_path, &script, &script_len)) {
    fprintf(stderr, "dbtool: %s: cannot read\n", steps_path);
    return 2;
  }
  status = db_open_fault(&db, db_path, DB_OPEN_WRITE, &fault);
  if (status != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    free(script);
    return 1;
  }

  p = script;
  while (*p != '\0') {
    char *line = p;
    char *end = strchr(p, '\n');
    char *cmd;
    char *arg = NULL;
    if (end != NULL) {
      *end = '\0';
      p = end + 1;
    } else {
      p += strlen(p);
    }
    while (*line == ' ' || *line == '\t') line++;
    {
      size_t n = strlen(line);
      while (n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\t' || line[n - 1] == '\r'))
        line[--n] = '\0';
    }
    if (*line == '\0' || *line == '#') continue;
    cmd = line;
    {
      char *sp = line;
      while (*sp != '\0' && *sp != ' ' && *sp != '\t') sp++;
      if (*sp != '\0') {
        *sp++ = '\0';
        while (*sp == ' ' || *sp == '\t') sp++;
        if (*sp != '\0') arg = sp;
      }
    }

    if (strcmp(cmd, "checker") == 0 && arg != NULL) {
      if (!dbtool_parse_hash(arg, checker_hash)) {
        fprintf(stderr, "dbtool: bad checker hash: %s\n", arg);
        rc = 2;
        break;
      }
    } else if (strcmp(cmd, "calls") == 0 && arg == NULL) {
      printf("calls %u\n", calls);
    } else if (strcmp(cmd, "reject") == 0 && arg != NULL && strlen(arg) < sizeof reject) {
      memcpy(reject, arg, strlen(arg) + 1u);
    } else if (strcmp(cmd, "add") == 0 && arg != NULL) {
      int step_rc = dbtool_steps_add(db, checker_hash, arg, &calls, reject);
      if (step_rc == 2) {
        rc = 2;
        break;
      }
      if (step_rc != 0 && rc == 0) rc = 1;
    } else if (strcmp(cmd, "dump") == 0 && arg == NULL) {
      DbToolBuf cur;
      if (!dbtool_dump_print(db, &cur)) {
        fprintf(stderr, "dbtool: dump failed\n");
        rc = 2;
        break;
      }
      free(last_dump.data);
      last_dump = cur;
      has_last = 1;
    } else if (strcmp(cmd, "same-dump") == 0 && arg == NULL) {
      DbToolBuf cur;
      if (!has_last) {
        fprintf(stderr, "dbtool: same-dump without dump\n");
        rc = 2;
        break;
      }
      if (!dbtool_dump_state(db, &cur)) {
        fprintf(stderr, "dbtool: dump failed\n");
        rc = 2;
        break;
      }
      if (cur.len == last_dump.len && (cur.len == 0 || memcmp(cur.data, last_dump.data, cur.len) == 0)) {
        puts("same");
      } else {
        puts("diff");
        if (rc == 0) rc = 1;
      }
      free(cur.data);
    } else if (strcmp(cmd, "block-txlog") == 0 && arg == NULL) {
      const char *sql =
        "CREATE TEMP TRIGGER block_txlog BEFORE INSERT ON main.txlog "
        "BEGIN SELECT RAISE(ABORT, 'blocked'); END;";
      if (sqlite3_exec(db, sql, NULL, NULL, NULL) != SQLITE_OK) {
        fprintf(stderr, "dbtool: block-txlog failed\n");
        rc = 2;
        break;
      }
    } else if (strcmp(cmd, "hold") == 0 && arg == NULL) {
      DbFault hfault = DB_FAULT_CORRUPT;
      if (holder != NULL) {
        fprintf(stderr, "dbtool: already held\n");
        rc = 2;
        break;
      }
      if (db_open_fault(&holder, db_path, DB_OPEN_WRITE, &hfault) != DB_OK ||
          sqlite3_exec(holder, "BEGIN IMMEDIATE;", NULL, NULL, NULL) != SQLITE_OK) {
        fprintf(stderr, "dbtool: hold failed\n");
        if (holder != NULL) {
          db_close(holder);
          holder = NULL;
        }
        rc = 2;
        break;
      }
    } else if (strcmp(cmd, "release") == 0 && arg == NULL) {
      if (holder == NULL) {
        fprintf(stderr, "dbtool: release without hold\n");
        rc = 2;
        break;
      }
      sqlite3_exec(holder, "ROLLBACK;", NULL, NULL, NULL);
      db_close(holder);
      holder = NULL;
    } else {
      fprintf(stderr, "dbtool: bad step: %s\n", cmd);
      rc = 2;
      break;
    }
  }

  if (holder != NULL) {
    sqlite3_exec(holder, "ROLLBACK;", NULL, NULL, NULL);
    db_close(holder);
  }
  free(last_dump.data);
  db_close(db);
  free(script);
  return rc;
}

static int dbtool_print(const char *path, const char *name) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  Arena arena;
  DeclList decls;
  Machine m;
  Diag diag;
  char *text = NULL;
  const char *shape = NULL;
  int rc;
  if (db_open_fault(&db, path, DB_OPEN_READ, &fault) != DB_OK) {
    fprintf(stderr, "dbtool: print %s: %s\n", name, db_fault_text(fault));
    return 1;
  }
  arena_init(&arena, (size_t)128 << 20);
  diag_init(&diag);
  if (!front_load(&arena, "<domain>", "", 0u, &decls, &diag)
      || !check_program(&arena, &decls, &m, &diag, CHECK_GUEST)) {
    diag_print(&diag, stderr);
    arena_release(&arena);
    db_close(db);
    return 1;
  }
  rc = export_def_text(db, &m, &arena, name, &text, &shape);
  arena_release(&arena);
  db_close(db);
  if (rc == 0) {
    fputs(text, stdout);
    free(text);
    return 0;
  }
  free(text);
  fprintf(stderr, "dbtool: print %s: %s\n", name, rc == 2 ? "out of memory" : (shape != NULL ? shape : "refused"));
  return 1;
}

static int dbtool_rename(const char *path, const char *old_name, const char *new_name) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  int before, after, rc;
  if (db_open_fault(&db, path, DB_OPEN_WRITE, &fault) != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  before = sqlite3_total_changes(db);
  rc = store_rename(db, old_name, new_name, stdout);
  after = sqlite3_total_changes(db);
  printf("changes %d\n", after - before);
  db_close(db);
  return rc;
}

/* Invalid surface names must leave all stored rows and the log unchanged. */
static int dbtool_rename_names(const char *path, const char *old_name) {
  static const char *const bad[] = {
    "", "bad name", "bad\"name", "bad\nname", "123", "def", "Type",
    "a.b", "a--comment", " a", "a ", "a := unit",
    "Nat", "unit", "transport", "S1", "now"
  };
  sqlite3 *db = NULL;
  DbToolBuf before = {0}, after = {0};
  FILE *out = tmpfile();
  int changes = 0, tx_before = 0, tx_after = 0;
  int ok = out != NULL && db_open(&db, path, DB_OPEN_WRITE) == DB_OK;
  size_t i;
  if (ok) {
    changes = sqlite3_total_changes(db);
    ok = dbtool_dump_state(db, &before)
      && dbtool_query_int(db, "SELECT count(*) FROM txlog", &tx_before) == SQLITE_OK;
  }
  for (i = 0; ok && i < sizeof bad / sizeof bad[0]; i++) {
    ok = store_rename(db, old_name, bad[i], out) == 1
      && sqlite3_total_changes(db) == changes;
    if (!ok) fprintf(stderr, "dbtool: invalid rename accepted at case %lu\n", (unsigned long)i);
  }
  ok = ok && dbtool_dump_state(db, &after)
    && dbtool_query_int(db, "SELECT count(*) FROM txlog", &tx_after) == SQLITE_OK
    && tx_before == tx_after && before.len == after.len
    && memcmp(before.data, after.data, before.len) == 0;
  free(before.data);
  free(after.data);
  if (out != NULL) fclose(out);
  db_close(db);
  if (ok) puts("rename names: passed");
  return ok ? 0 : 1;
}

static int dbtool_plan(const char *path) {
  sqlite3 *db = NULL;
  sqlite3_stmt *stmt = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  static const unsigned char zero[DB_HASH_BYTES] = {0};
  int sr;
  if (db_open_fault(&db, path, DB_OPEN_READ, &fault) != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  if (sqlite3_prepare_v2(db, "EXPLAIN QUERY PLAN " QUERY_SIG_SQL, -1, &stmt, NULL) != SQLITE_OK
      || sqlite3_bind_blob(stmt, 1, zero, DB_HASH_BYTES, SQLITE_STATIC) != SQLITE_OK
      || sqlite3_bind_text(stmt, 2, STORE_NAMESPACE, -1, SQLITE_STATIC) != SQLITE_OK) {
    fprintf(stderr, "dbtool: plan: %s\n", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    db_close(db);
    return 1;
  }
  while ((sr = sqlite3_step(stmt)) == SQLITE_ROW) {
    printf("%s\n", dbtool_col_text(stmt, 3));
  }
  sqlite3_finalize(stmt);
  if (sr != SQLITE_DONE) {
    fprintf(stderr, "dbtool: plan: %s\n", sqlite3_errmsg(db));
    db_close(db);
    return 1;
  }
  db_close(db);
  return 0;
}

static int dbtool_keep(const char *path, int count, char **hashes_hex) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  Arena arena;
  DeclList decls;
  Machine m;
  Diag diag;
  unsigned char *keep = NULL;
  char *text = NULL;
  size_t len = 0;
  int i, rc;
  if (count > 0) {
    keep = (unsigned char *)malloc((size_t)count * DB_HASH_BYTES);
    if (keep == NULL) {
      fprintf(stderr, "dbtool: keep: out of memory\n");
      return 2;
    }
    for (i = 0; i < count; i++) {
      if (!dbtool_parse_hash(hashes_hex[i], keep + (size_t)i * DB_HASH_BYTES)) {
        fprintf(stderr, "dbtool: keep: bad hash %s\n", hashes_hex[i]);
        free(keep);
        return 2;
      }
    }
  }
  if (db_open_fault(&db, path, DB_OPEN_READ, &fault) != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    free(keep);
    return 1;
  }
  arena_init(&arena, (size_t)128 << 20);
  diag_init(&diag);
  if (!front_load(&arena, "<domain>", "", 0u, &decls, &diag)
      || !check_program(&arena, &decls, &m, &diag, CHECK_GUEST)) {
    diag_print(&diag, stderr);
    arena_release(&arena);
    db_close(db);
    free(keep);
    return 1;
  }
  rc = export_text(db, &m, &arena, keep, (uint32_t)count, &text, &len, stdout);
  arena_release(&arena);
  db_close(db);
  free(keep);
  if (rc == 0 && len > 0) fwrite(text, 1, len, stdout);
  free(text);
  return rc;
}

static int dbtool_unfolds(const char *path) {
  sqlite3 *db = NULL;
  sqlite3_stmt *stmt = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  int sr;
  if (db_open_fault(&db, path, DB_OPEN_READ, &fault) != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  if (sqlite3_prepare_v2(db,
        "SELECT coalesce((SELECT min(name) FROM names WHERE namespace = ?1 AND hash = u.from_hash), lower(hex(u.from_hash))),"
        " coalesce((SELECT min(name) FROM names WHERE namespace = ?1 AND hash = u.to_hash), lower(hex(u.to_hash)))"
        " FROM unfolds u ORDER BY 1, 2;",
        -1, &stmt, NULL) != SQLITE_OK
      || sqlite3_bind_text(stmt, 1, STORE_NAMESPACE, -1, SQLITE_STATIC) != SQLITE_OK) {
    fprintf(stderr, "dbtool: unfolds: %s\n", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    db_close(db);
    return 1;
  }
  while ((sr = sqlite3_step(stmt)) == SQLITE_ROW) {
    printf("%s %s\n", dbtool_col_text(stmt, 0), dbtool_col_text(stmt, 1));
  }
  sqlite3_finalize(stmt);
  if (sr != SQLITE_DONE) {
    fprintf(stderr, "dbtool: unfolds: %s\n", sqlite3_errmsg(db));
    db_close(db);
    return 1;
  }
  db_close(db);
  return 0;
}

static int dbtool_map_refs(const char *path, const char *name, const char *old_hex, const char *new_hex) {
  sqlite3 *db = NULL;
  sqlite3_stmt *stmt = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  unsigned char old_hash[DB_HASH_BYTES];
  unsigned char new_hash[DB_HASH_BYTES];
  int count_only = strcmp(new_hex, "-") == 0;
  const void *blob = NULL;
  int blen = 0;
  int sr;
  TreeBuf out;
  size_t hits = 0;
  size_t i;
  if (!dbtool_parse_hash(old_hex, old_hash)) {
    fprintf(stderr, "dbtool: map-refs: bad old hash %s\n", old_hex);
    return 2;
  }
  if (!count_only && !dbtool_parse_hash(new_hex, new_hash)) {
    fprintf(stderr, "dbtool: map-refs: bad new hash %s\n", new_hex);
    return 2;
  }
  if (db_open_fault(&db, path, DB_OPEN_READ, &fault) != DB_OK) {
    printf("fault %s\n", db_fault_text(fault));
    return 1;
  }
  if (sqlite3_prepare_v2(db,
        "SELECT d.tree FROM names n JOIN defs d ON d.hash = n.hash WHERE n.namespace = ?1 AND n.name = ?2;",
        -1, &stmt, NULL) != SQLITE_OK
      || sqlite3_bind_text(stmt, 1, STORE_NAMESPACE, -1, SQLITE_STATIC) != SQLITE_OK
      || sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC) != SQLITE_OK) {
    fprintf(stderr, "dbtool: map-refs: %s\n", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    db_close(db);
    return 1;
  }
  sr = sqlite3_step(stmt);
  if (sr == SQLITE_DONE) {
    fprintf(stderr, "dbtool: map-refs: no name %s\n", name);
    sqlite3_finalize(stmt);
    db_close(db);
    return 1;
  }
  if (sr != SQLITE_ROW) {
    fprintf(stderr, "dbtool: map-refs: %s\n", sqlite3_errmsg(db));
    sqlite3_finalize(stmt);
    db_close(db);
    return 1;
  }
  blob = sqlite3_column_blob(stmt, 0);
  blen = sqlite3_column_bytes(stmt, 0);
  tree_buf_init(&out);
  if (blob == NULL || blen <= 0
      || !tree_map_refs(count_only ? NULL : &out, (const unsigned char *)blob, (size_t)blen,
                        old_hash, count_only ? NULL : new_hash, 1u, &hits)) {
    printf("fault %s\n", db_fault_text(DB_FAULT_CORRUPT));
    tree_buf_free(&out);
    sqlite3_finalize(stmt);
    db_close(db);
    return 1;
  }
  sqlite3_finalize(stmt);
  db_close(db);
  printf("hits %lu\n", (unsigned long)hits);
  if (!count_only) {
    for (i = 0; i < out.len; i++)
      printf("%02x", out.bytes[i]);
    putchar('\n');
  }
  tree_buf_free(&out);
  return 0;
}

int main(int argc, char **argv) {
  if (argc == 2 && strcmp(argv[1], "kat") == 0)
    return dbtool_kat();
  if (argc == 3 && strcmp(argv[1], "bytes") == 0)
    return dbtool_bytes(argv[2]);
  if (argc == 3 && strcmp(argv[1], "open") == 0)
    return dbtool_open(argv[2]);
  if (argc == 3 && strcmp(argv[1], "fk") == 0)
    return dbtool_fk(argv[2]);
  if (argc == 4 && strcmp(argv[1], "hold") == 0)
    return dbtool_hold(argv[2], argv[3]);
  if (argc == 3 && strcmp(argv[1], "full") == 0)
    return dbtool_full(argv[2]);
  if (argc == 3 && strcmp(argv[1], "corrupt") == 0)
    return dbtool_corrupt(argv[2]);
  if (argc == 3 && strcmp(argv[1], "hash") == 0)
    return dbtool_hash(argv[2], CHECK_GUEST);
  if (argc == 3 && strcmp(argv[1], "hash-kit") == 0)
    return dbtool_hash(argv[2], CHECK_KIT);
  if (argc == 3 && strcmp(argv[1], "dump") == 0)
    return dbtool_dump(argv[2]);
  if (argc == 4 && strcmp(argv[1], "steps") == 0)
    return dbtool_steps(argv[2], argv[3]);
  if (argc == 4 && strcmp(argv[1], "print") == 0)
    return dbtool_print(argv[2], argv[3]);
  if (argc == 5 && strcmp(argv[1], "rename") == 0)
    return dbtool_rename(argv[2], argv[3], argv[4]);
  if (argc == 4 && strcmp(argv[1], "rename-names") == 0)
    return dbtool_rename_names(argv[2], argv[3]);
  if (argc == 3 && strcmp(argv[1], "plan") == 0)
    return dbtool_plan(argv[2]);
  if (argc == 3 && strcmp(argv[1], "live") == 0)
    return dbtool_live(argv[2]);
  if (argc >= 3 && strcmp(argv[1], "keep") == 0)
    return dbtool_keep(argv[2], argc - 3, argv + 3);
  if (argc == 3 && strcmp(argv[1], "unfolds") == 0)
    return dbtool_unfolds(argv[2]);
  if (argc == 6 && strcmp(argv[1], "map-refs") == 0)
    return dbtool_map_refs(argv[2], argv[3], argv[4], argv[5]);
  fprintf(stderr, "usage: dbtool kat | dbtool bytes HEX | dbtool open PATH | dbtool fk PATH | dbtool hold PATH MS | dbtool full PATH | dbtool corrupt PATH | dbtool hash FILE | dbtool hash-kit FILE | dbtool dump PATH | dbtool steps FILE PATH | dbtool print PATH NAME | dbtool rename PATH OLD NEW | dbtool plan PATH | dbtool live PATH | dbtool keep PATH [HASH ...] | dbtool unfolds PATH | dbtool map-refs PATH NAME OLD NEW\n");
  return 2;
}
