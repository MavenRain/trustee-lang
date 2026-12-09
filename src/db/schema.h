/* The codebase database schema (S3 U2, D-3, rulings Q-S3-2 and Q-S3-3).
 * Shared by src/db/db.c and probe/sqlite-probe.c so the probe and the
 * database use one DDL text. */
#ifndef TRUSTEE_DB_SCHEMA_H
#define TRUSTEE_DB_SCHEMA_H

#define DB_SCHEMA_TABLES 6

#define DB_SCHEMA_DDL \
  "CREATE TABLE defs (hash BLOB PRIMARY KEY CHECK (typeof(hash) = 'blob' AND length(hash) = 32)," \
  "  kind TEXT NOT NULL CHECK (kind IN ('term','type','test','contract','proof'))," \
  "  tree BLOB NOT NULL," \
  "  type_hash BLOB CHECK (type_hash IS NULL OR" \
  "    (typeof(type_hash) = 'blob' AND length(type_hash) = 32))) WITHOUT ROWID;" \
  "CREATE TABLE refs (from_hash BLOB NOT NULL REFERENCES defs(hash)," \
  "  to_hash BLOB NOT NULL REFERENCES defs(hash)," \
  "  PRIMARY KEY (from_hash, to_hash)) WITHOUT ROWID;" \
  "CREATE TABLE unfolds (from_hash BLOB NOT NULL REFERENCES defs(hash)," \
  "  to_hash BLOB NOT NULL REFERENCES defs(hash)," \
  "  PRIMARY KEY (from_hash, to_hash)) WITHOUT ROWID;" \
  "CREATE TABLE names (namespace TEXT NOT NULL, name TEXT NOT NULL," \
  "  hash BLOB NOT NULL REFERENCES defs(hash)," \
  "  PRIMARY KEY (namespace, name)) WITHOUT ROWID;" \
  "CREATE TABLE checks (hash BLOB NOT NULL REFERENCES defs(hash)," \
  "  checker_hash BLOB NOT NULL CHECK (typeof(checker_hash) = 'blob' AND length(checker_hash) = 32)," \
  "  kind TEXT NOT NULL CHECK (kind IN ('typed','test','contract','law'))," \
  "  verdict TEXT NOT NULL, cost INTEGER NOT NULL," \
  "  PRIMARY KEY (hash, kind)) WITHOUT ROWID;" \
  "CREATE TABLE txlog (id INTEGER PRIMARY KEY," \
  "  verb TEXT NOT NULL CHECK (verb IN ('add','rename')), names TEXT NOT NULL," \
  "  repointed TEXT NOT NULL, new_hashes TEXT NOT NULL, counts TEXT NOT NULL," \
  "  gov_proof BLOB);" \
  "CREATE INDEX defs_type ON defs(type_hash);"

#endif
