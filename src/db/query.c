/* The read verb of langc (S3 U7). Ported from notary-lang 215253e. See
 * query.h. */
#include <string.h>

#include "db/export.h"
#include "db/poseidon2.h"
#include "db/query.h"
#include "db/store.h"
#include "db/tree.h"
#include "front/front.h"
#include "front/lexer.h"

/* The name ?1 in namespace ?2 with its hash and kind. */
#define QUERY_NAME_SQL \
  "SELECT n.name, n.hash, d.kind FROM names n JOIN defs d ON d.hash = n.hash WHERE n.name = ?1 AND n.namespace = ?2"
/* The defs row ?1 and its names in namespace ?2, sorted, as one row. */
#define QUERY_HASH_SQL \
  "SELECT d.hash, d.kind, d.type_hash, (SELECT json_group_array(n.name ORDER BY n.name) FROM names n" \
  " WHERE n.hash = d.hash AND n.namespace = ?2) FROM defs d WHERE d.hash = ?1"
/* The refs from ?1, each target with its name in namespace ?2 ('' for none). */
#define QUERY_REFS_SQL \
  "SELECT coalesce(n.name, ''), r.to_hash FROM refs r LEFT JOIN names n ON n.hash = r.to_hash AND n.namespace = ?2" \
  " WHERE r.from_hash = ?1 ORDER BY 1, 2"
/* The transitive named dependents of ?1. */
#define QUERY_DEPENDENTS_SQL STORE_DEPENDENTS_SQL " ORDER BY n.name, n.hash"
/* The txlog rows whose names array holds ?1, oldest first. */
#define QUERY_HISTORY_SQL \
  "SELECT t.id, t.verb, t.names, t.counts FROM txlog t" \
  " WHERE EXISTS (SELECT 1 FROM json_each(t.names) j WHERE j.value = ?1) ORDER BY t.id"
/* Direct callers of ?1, dual of QUERY_REFS_SQL. */
#define QUERY_CALLERS_SQL \
  "SELECT coalesce(n.name, ''), r.from_hash FROM refs r LEFT JOIN names n ON n.hash = r.from_hash AND n.namespace = ?2" \
  " WHERE r.to_hash = ?1 ORDER BY 1, 2"
/* The type_hash of defs row ?1. */
#define QUERY_TYPE_SQL "SELECT type_hash FROM defs WHERE hash = ?1"
/* QUERY_SIG_SQL (find-by-signature) is in query.h: dbtool explains it. */

#define QUERY_SIG_MAX_BYTES ((size_t)1 << 20)

/* One bound value: a 32-byte blob when HASH is not NULL, else TEXT. */
typedef struct {
  const unsigned char *hash;
  const char *text;
} QueryArg;

/* Prints one result row of ST on OUT. */
typedef void (*QueryRow)(sqlite3_stmt *st, FILE *out);

/* One form: prints the lines of ARG on OUT; gives the exit code 0 or 1. */
typedef int (*QueryForm)(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out);

/* Column COL of ST as a JSON string of lowercase hex ("" for NULL). */
static void query_hex(FILE *out, sqlite3_stmt *st, int col) {
  const unsigned char *b = sqlite3_column_blob(st, col);
  int n = b != NULL ? sqlite3_column_bytes(st, col) : 0;
  int i;
  fputc('"', out);
  for (i = 0; i < n; i++)
    fprintf(out, "%02x", b[i]);
  fputc('"', out);
}

/* Column COL of ST as a JSON string ("" for NULL). */
static void query_text(FILE *out, sqlite3_stmt *st, int col) {
  const unsigned char *t = sqlite3_column_text(st, col);
  store_json(out, t != NULL ? (const char *)t : "");
}

/* Column COL of ST (JSON text as stored) as is ("null" for NULL). */
static void query_raw(FILE *out, sqlite3_stmt *st, int col) {
  const unsigned char *t = sqlite3_column_text(st, col);
  fputs(t != NULL ? (const char *)t : "null", out);
}

/* {"name":..,"hash":..,"kind":..} from the columns name, hash, kind. */
static void query_name_row(sqlite3_stmt *st, FILE *out) {
  fputs("{\"name\":", out);
  query_text(out, st, 0);
  fputs(",\"hash\":", out);
  query_hex(out, st, 1);
  fputs(",\"kind\":", out);
  query_text(out, st, 2);
  fputs("}\n", out);
}

/* {"hash":..,"kind":..,"type":..,"names":[..]} from the columns hash,
   kind, type_hash, names (a JSON array). */
static void query_def_row(sqlite3_stmt *st, FILE *out) {
  fputs("{\"hash\":", out);
  query_hex(out, st, 0);
  fputs(",\"kind\":", out);
  query_text(out, st, 1);
  fputs(",\"type\":", out);
  query_hex(out, st, 2);
  fputs(",\"names\":", out);
  query_raw(out, st, 3);
  fputs("}\n", out);
}

/* {"name":..,"hash":..} from the columns name, hash (refs, dependents). */
static void query_pair_row(sqlite3_stmt *st, FILE *out) {
  fputs("{\"name\":", out);
  query_text(out, st, 0);
  fputs(",\"hash\":", out);
  query_hex(out, st, 1);
  fputs("}\n", out);
}

/* {"id":N,"verb":..,"names":[..],"counts":{..}} (names, counts as stored). */
static void query_tx_row(sqlite3_stmt *st, FILE *out) {
  fprintf(out, "{\"id\":%lld,\"verb\":", (long long)sqlite3_column_int64(st, 0));
  query_text(out, st, 1);
  fputs(",\"names\":", out);
  query_raw(out, st, 2);
  fputs(",\"counts\":", out);
  query_raw(out, st, 3);
  fputs("}\n", out);
}

/* One "db" fault line on OUT: the DbFault text of the last SQLite error of
   DB (D-4). Call it before the statement is finalized. */
static void query_db_fault(sqlite3 *db, FILE *out) {
  store_fault_line(out, "query", NULL, "", db_fault_text(db_fault(sqlite3_errcode(db) & 0xff)), STORE_KIND_DB);
}

/* Prepares SQL, binds the N values of ARGS as ?1.., and calls ROW (when not
   NULL) for each result row. When OUT_LIMIT > 0, stops early once ftell(OUT)
   exceeds OUT_LIMIT so bounded callers never buffer unbounded rows. Gives the
   row count, or -1 after one fault line on OUT. */
static int query_rows(sqlite3 *db, const char *sql, const QueryArg *args, int n, QueryRow row, size_t out_limit, FILE *out) {
  sqlite3_stmt *st = NULL;
  int rc = sqlite3_prepare_v2(db, sql, -1, &st, NULL);
  int count = 0;
  int truncated = 0;
  int k;
  for (k = 0; k < n && rc == SQLITE_OK; k++)
    rc = args[k].hash != NULL ? sqlite3_bind_blob(st, k + 1, args[k].hash, DB_HASH_BYTES, SQLITE_STATIC)
                              : sqlite3_bind_text(st, k + 1, args[k].text, -1, SQLITE_STATIC);
  for (rc = rc == SQLITE_OK ? sqlite3_step(st) : rc; rc == SQLITE_ROW; rc = sqlite3_step(st)) {
    if (row != NULL) row(st, out);
    count++;
    if (out_limit > 0u) {
      long pos = ftell(out);
      if (pos >= 0 && (size_t)pos > out_limit) {
        truncated = 1;
        break;
      }
    }
  }
  if (!truncated && rc != SQLITE_DONE)
    query_db_fault(db, out);
  sqlite3_finalize(st);
  return (truncated || rc == SQLITE_DONE) ? count : -1;
}

/* Parses 64 hex chars (either case) into HASH. Gives 1 on success, else 0. */
static int query_parse_hex(const char *text, unsigned char hash[DB_HASH_BYTES]) {
  static const char digits[] = "0123456789abcdef0123456789ABCDEF";
  size_t i;
  int ok;
  if (text == NULL) return 0;
  ok = strlen(text) == 2u * DB_HASH_BYTES;
  memset(hash, 0, DB_HASH_BYTES);
  for (i = 0; ok && i < 2u * DB_HASH_BYTES; i++) {
    const char *d = strchr(digits, text[i]);
    ok = text[i] != '\0' && d != NULL;
    if (ok) hash[i / 2u] = (unsigned char)((hash[i / 2u] << 4) | ((d - digits) % 16));
  }
  return ok;
}

static void query_hex_bytes(FILE *out, const unsigned char hash[DB_HASH_BYTES]) {
  size_t i;
  fputc('"', out);
  for (i = 0; i < DB_HASH_BYTES; i++) fprintf(out, "%02x", hash[i]);
  fputc('"', out);
}

/* HASH gets the 32 bytes of TEXT (64 hex chars, either case), and the defs
   row of HASH must exist. Gives 1, or 0 after one fault line on OUT. */
static int query_hash_arg(sqlite3 *db, const char *text, unsigned char hash[DB_HASH_BYTES], FILE *out) {
  QueryArg arg = {hash, NULL};
  int rows;
  if (!query_parse_hex(text, hash)) {
    store_fault_line(out, "query", NULL, "", "bad hash", STORE_KIND_DEFINITION);
    return 0;
  }
  rows = query_rows(db, "SELECT 1 FROM defs WHERE hash = ?1", &arg, 1, NULL, 0u, out);
  if (rows == 0) store_fault_line(out, "query", hash, "", "no def", STORE_KIND_DEFINITION);
  return rows > 0;
}

/* A form on a HASH arg: the hash check, then SQL with ?1 = the hash and
   ?2 = the namespace, ROW for each row. */
static int query_on_hash(sqlite3 *db, const QueryEnv *env, const char *arg, const char *sql, QueryRow row, FILE *out) {
  unsigned char hash[DB_HASH_BYTES];
  QueryArg args[2] = {{hash, NULL}, {NULL, STORE_NAMESPACE}};
  size_t limit = env != NULL ? env->out_limit : 0u;
  return query_hash_arg(db, arg, hash, out) && query_rows(db, sql, args, 2, row, limit, out) >= 0 ? 0 : 1;
}

static int query_name(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  QueryArg args[2] = {{NULL, arg}, {NULL, STORE_NAMESPACE}};
  size_t limit = env != NULL ? env->out_limit : 0u;
  int rows;
  rows = query_rows(db, QUERY_NAME_SQL, args, 2, query_name_row, limit, out);
  if (rows == 0) store_fault_line(out, "query", NULL, arg, "no name", STORE_KIND_DEFINITION);
  return rows > 0 ? 0 : 1;
}

static int query_hash(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  return query_on_hash(db, env, arg, QUERY_HASH_SQL, query_def_row, out);
}

static int query_refs(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  return query_on_hash(db, env, arg, QUERY_REFS_SQL, query_pair_row, out);
}

static int query_dependents(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  return query_on_hash(db, env, arg, QUERY_DEPENDENTS_SQL, query_pair_row, out);
}

static int query_history(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  QueryArg args[1] = {{NULL, arg}};
  size_t limit = env != NULL ? env->out_limit : 0u;
  return query_rows(db, QUERY_HISTORY_SQL, args, 1, query_tx_row, limit, out) >= 0 ? 0 : 1;
}

static int query_callers(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  return query_on_hash(db, env, arg, QUERY_CALLERS_SQL, query_pair_row, out);
}

static int query_type(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  unsigned char hash[DB_HASH_BYTES];
  unsigned char type_hash[DB_HASH_BYTES];
  sqlite3_stmt *st = NULL;
  const char *type_text = NULL;
  const char *shape = NULL;
  int rc;
  if (env == NULL || env->arena == NULL || env->domain == NULL) {
    store_fault_line(out, "query", NULL, "", "no domain", STORE_KIND_DEFINITION);
    return 1;
  }
  if (!query_hash_arg(db, arg, hash, out)) return 1;
  rc = sqlite3_prepare_v2(db, QUERY_TYPE_SQL, -1, &st, NULL);
  if (rc == SQLITE_OK) rc = sqlite3_bind_blob(st, 1, hash, DB_HASH_BYTES, SQLITE_STATIC);
  if (rc == SQLITE_OK) rc = sqlite3_step(st);
  if (rc != SQLITE_ROW) {
    if (rc == SQLITE_DONE)
      store_fault_line(out, "query", hash, "", "no def", STORE_KIND_DEFINITION);
    else
      query_db_fault(db, out);
    sqlite3_finalize(st);
    return 1;
  }
  if (sqlite3_column_type(st, 0) == SQLITE_NULL) {
    sqlite3_finalize(st);
    store_fault_line(out, "query", hash, "", "no type", STORE_KIND_DEFINITION);
    return 1;
  }
  {
    const void *blob = sqlite3_column_blob(st, 0);
    int len = sqlite3_column_bytes(st, 0);
    if (blob == NULL || len != DB_HASH_BYTES) {
      sqlite3_finalize(st);
      store_fault_line(out, "query", hash, "", "bad type hash", STORE_KIND_DEFINITION);
      return 1;
    }
    memcpy(type_hash, blob, DB_HASH_BYTES);
  }
  sqlite3_finalize(st);
  rc = export_type_text(db, env->domain, env->arena, type_hash, &type_text, &shape);
  if (rc == 2) {
    store_fault_line(out, "query", hash, "", "no memory", STORE_KIND_DEFINITION);
    return 1;
  }
  if (rc != 0) {
    store_fault_line(out, "query", hash, "", shape != NULL ? shape : "no surface form", STORE_KIND_DEFINITION);
    return 1;
  }
  fputs("{\"hash\":", out);
  query_hex_bytes(out, hash);
  fputs(",\"type\":", out);
  query_hex_bytes(out, type_hash);
  fputs(",\"type_text\":", out);
  store_json(out, type_text);
  fputs("}\n", out);
  return 0;
}

/* Guard g1 for find-by-signature: ARG must lex cleanly, be non-empty, have
   balanced parens (never below 0), and contain no `def` or `:=` token. */
static int query_sig_guard_tokens(Arena *arena, const char *arg, size_t arg_len, Diag *diag) {
  TokenList toks;
  size_t i;
  size_t depth = 0u;
  if (!lex_source(arena, "<signature>", arg, arg_len, &toks, diag)) return 0;
  if (toks.count <= 1u) return diag_fail(diag, "QUERY_SIG", NULL, "empty signature");
  for (i = 0; i < toks.count; i++) {
    TokKind k = toks.items[i].kind;
    if (k == TOK_LPAREN) {
      depth++;
    } else if (k == TOK_RPAREN) {
      if (depth == 0u) return diag_fail(diag, "QUERY_SIG", NULL, "unbalanced ')' in signature");
      depth--;
    } else if (k == TOK_KW_DEF || k == TOK_DEFINE) {
      return diag_fail(diag, "QUERY_SIG", NULL, "declaration token in signature");
    }
  }
  if (depth != 0u) return diag_fail(diag, "QUERY_SIG", NULL, "unbalanced '(' in signature");
  return 1;
}

/* Type-checks text signature ARG via a closed probe def and computes its
   canonical type hash. Leaves DIAG set on refusal and returns 0. */
static int query_sig_hash(const QueryEnv *env, const char *arg, unsigned char out_hash[DB_HASH_BYTES]) {
  static const char probe_name[] = "trusteeSigProbe";
  static const char prefix[] = "def trusteeSigProbe : (\n";
  static const char mid[] = "\n) -> (\n";
  static const char suffix[] = "\n) := fun trusteeSigX => trusteeSigX\n";
  Diag local_diag;
  Diag *diag = env->diag != NULL ? env->diag : &local_diag;
  size_t arg_len = arg != NULL ? strlen(arg) : 0u;
  size_t probe_len;
  char *probe;
  char *dst;
  DeclList decls;
  Machine probe_m;
  uint32_t i;
  uint32_t prog_count = 0u;
  uint32_t probe_idx = 0u;
  const Core *quoted;
  TreeRefs refs;
  TreeBuf buf_a;
  TreeBuf buf_b;
  int ok;
  if (env->diag == NULL) diag_init(&local_diag);
  if (arg_len > QUERY_SIG_MAX_BYTES) return diag_fail(diag, "QUERY_SIG", NULL, "signature exceeds 1 MiB");
  if (!query_sig_guard_tokens(env->arena, arg, arg_len, diag)) return 0;
  probe_len = (sizeof prefix - 1u) + arg_len + (sizeof mid - 1u) + arg_len + (sizeof suffix - 1u);
  probe = arena_alloc(env->arena, probe_len + 1u);
  if (probe == NULL) return diag_fail(diag, "OOM", NULL, "out of memory");
  dst = probe;
  memcpy(dst, prefix, sizeof prefix - 1u);
  dst += sizeof prefix - 1u;
  if (arg_len > 0u) memcpy(dst, arg, arg_len);
  dst += arg_len;
  memcpy(dst, mid, sizeof mid - 1u);
  dst += sizeof mid - 1u;
  if (arg_len > 0u) memcpy(dst, arg, arg_len);
  dst += arg_len;
  memcpy(dst, suffix, sizeof suffix - 1u);
  dst += sizeof suffix - 1u;
  *dst = '\0';
  if (!front_load(env->arena, "<signature>", probe, probe_len, &decls, diag)) return 0;
  if (!check_program(env->arena, &decls, &probe_m, diag, env->mode)) return 0;
  /* Guard g2: exactly one program def, named trusteeSigProbe. */
  for (i = 0; i < probe_m.def_count; i++) {
    if (probe_m.defs[i].origin == ORIGIN_PROGRAM) {
      prog_count++;
      probe_idx = i;
    }
  }
  if (prog_count != 1u || strcmp(probe_m.defs[probe_idx].name, probe_name) != 0
      || probe_m.defs[probe_idx].type == NULL) {
    return diag_fail(diag, "QUERY_SIG", NULL, "signature probe invariant failed");
  }
  probe_m.fuel = EVAL_FUEL_STEPS;
  probe_m.depth = 0u;
  quoted = quote_value(&probe_m, 0u, probe_m.defs[probe_idx].type);
  if (quoted == NULL || quoted->kind != CORE_PI || quoted->a == NULL || quoted->b == NULL) {
    return diag_fail(diag, "QUERY_SIG", NULL, "signature probe type is not a function");
  }
  refs.m = &probe_m;
  refs.hashes = NULL;
  refs.known = NULL;
  refs.used = NULL;
  tree_buf_init(&buf_a);
  tree_buf_init(&buf_b);
  tree_encode(&buf_a, &refs, quoted->a);
  tree_encode(&buf_b, &refs, quoted->b);
  /* Guard g3: both halves of (ARG) -> (ARG) encode identically. */
  ok = !buf_a.failed && !buf_b.failed && buf_a.len == buf_b.len
      && (buf_a.len == 0u || memcmp(buf_a.bytes, buf_b.bytes, buf_a.len) == 0);
  if (ok) {
    P2Params params;
    p2_params(&params);
    p2_hash(out_hash, &params, buf_a.bytes, buf_a.len);
  } else {
    diag_fail(diag, "QUERY_SIG", NULL, "signature cannot be encoded");
  }
  tree_buf_free(&buf_a);
  tree_buf_free(&buf_b);
  return ok;
}

static int query_find_by_signature(sqlite3 *db, const QueryEnv *env, const char *arg, FILE *out) {
  unsigned char type_hash[DB_HASH_BYTES];
  QueryArg args[2] = {{type_hash, NULL}, {NULL, STORE_NAMESPACE}};
  if (!query_parse_hex(arg, type_hash)) {
    if (env == NULL || env->arena == NULL) {
      store_fault_line(out, "query", NULL, "", "no domain", STORE_KIND_DEFINITION);
      return 1;
    }
    if (!query_sig_hash(env, arg, type_hash)) {
      store_fault_line(out, "query", NULL, "", "bad signature", STORE_KIND_DEFINITION);
      return 1;
    }
  }
  return query_rows(db, QUERY_SIG_SQL, args, 2, query_pair_row, env != NULL ? env->out_limit : 0u, out) >= 0 ? 0 : 1;
}

static const struct {
  const char *word;
  QueryForm form;
} QUERY_FORMS[] = {
  {"name", query_name},
  {"hash", query_hash},
  {"refs", query_refs},
  {"dependents", query_dependents},
  {"history", query_history},
  {"callers", query_callers},
  {"type", query_type},
  {"find-by-signature", query_find_by_signature},
};

static QueryForm query_find(const char *word) {
  size_t i;
  for (i = 0; i < sizeof QUERY_FORMS / sizeof QUERY_FORMS[0]; i++)
    if (strcmp(QUERY_FORMS[i].word, word) == 0) return QUERY_FORMS[i].form;
  return NULL;
}

int query_form_known(const char *form) {
  return query_find(form) != NULL;
}

int query_run_env(sqlite3 *db, const QueryEnv *env, const char *form, const char *arg, FILE *out) {
  QueryForm run = query_find(form);
  return run != NULL ? run(db, env, arg, out) : 2;
}

int query_run(sqlite3 *db, const char *form, const char *arg, FILE *out) {
  return query_run_env(db, NULL, form, arg, out);
}
