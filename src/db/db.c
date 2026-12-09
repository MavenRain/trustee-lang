/* The codebase database (S3 U2). See db/db.h. */
#include <stddef.h>

#include "db/db.h"
#include "db/schema.h"

/* The schema of db/schema.h, in one transaction with the user_version write. */
static const char DB_SCHEMA[] =
  "BEGIN IMMEDIATE;"
  DB_SCHEMA_DDL
  "PRAGMA user_version = 1;"
  "COMMIT;";

DbFault db_fault(int sqlite_code) {
  switch (sqlite_code & 0xff) {
    case SQLITE_OK:
    case SQLITE_ROW:
    case SQLITE_DONE:
      return DB_FAULT_OK;
    case SQLITE_BUSY:
    case SQLITE_LOCKED:
      return DB_FAULT_BUSY;
    case SQLITE_FULL:
    case SQLITE_NOMEM:
    case SQLITE_TOOBIG:
      return DB_FAULT_FULL;
    default:
      return DB_FAULT_CORRUPT;
  }
}

const char *db_fault_text(DbFault fault) {
  switch (fault) {
    case DB_FAULT_OK: return "Ok";
    case DB_FAULT_BUSY: return "Busy";
    case DB_FAULT_FULL: return "Full";
    case DB_FAULT_CORRUPT: return "Corrupt";
  }
  return "Corrupt";
}

/* The integer of the one-row PRAGMA SQL, or -1 when the read fails.
 * If RC_OUT is non-NULL, *RC_OUT gets SQLITE_OK on a row or the SQLite
 * error code (SQLITE_ERROR if no row came back). */
static int db_pragma_int(sqlite3 *db, const char *sql, int *rc_out) {
  sqlite3_stmt *stmt = NULL;
  int value = -1;
  int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
  int fin;
  if (rc != SQLITE_OK) {
    if (rc_out) *rc_out = rc;
    return -1;
  }
  rc = sqlite3_step(stmt);
  if (rc == SQLITE_ROW) {
    value = sqlite3_column_int(stmt, 0);
    fin = sqlite3_finalize(stmt);
    if (rc_out) *rc_out = fin;
    return fin == SQLITE_OK ? value : -1;
  }
  fin = sqlite3_finalize(stmt);
  if (rc_out) *rc_out = rc != SQLITE_DONE ? rc : (fin != SQLITE_OK ? fin : SQLITE_ERROR);
  return -1;
}

int db_foreign_keys(sqlite3 *db) {
  return db_pragma_int(db, "PRAGMA foreign_keys", NULL);
}

/* Makes the schema when the file is new (user_version 0). DB_OPEN_READ
 * writes no schema: user_version 0 there is DB_ERR_VERSION. */
static DbStatus db_schema(sqlite3 *db, DbMode mode, DbFault *fault) {
  int rc = SQLITE_OK;
  int version = db_pragma_int(db, "PRAGMA user_version", &rc);
  if (rc != SQLITE_OK) {
    if (fault) *fault = db_fault(rc);
    return DB_ERR_VERSION;
  }
  if (version == DB_USER_VERSION) {
    if (fault) *fault = DB_FAULT_OK;
    return DB_OK;
  }
  if (version != 0 || mode == DB_OPEN_READ) {
    if (fault) *fault = DB_FAULT_CORRUPT;
    return DB_ERR_VERSION;
  }
  rc = sqlite3_exec(db, DB_SCHEMA, NULL, NULL, NULL);
  if (rc == SQLITE_OK) {
    if (fault) *fault = DB_FAULT_OK;
    return DB_OK;
  }
  if (fault) *fault = db_fault(rc);
  sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
  return DB_ERR_SCHEMA;
}

/* The busy timeout comes before the pragmas. */
DbStatus db_setup(sqlite3 *db, DbMode mode, DbFault *fault) {
  int rc;
  int fk;
  if (fault) *fault = DB_FAULT_CORRUPT;
  sqlite3_busy_timeout(db, DB_BUSY_MS);
  rc = sqlite3_exec(db, "PRAGMA foreign_keys = ON", NULL, NULL, NULL);
  if (rc != SQLITE_OK) {
    if (fault) *fault = db_fault(rc);
    return DB_ERR_PRAGMA;
  }
  fk = db_pragma_int(db, "PRAGMA foreign_keys", &rc);
  if (rc != SQLITE_OK) {
    if (fault) *fault = db_fault(rc);
    return DB_ERR_FK_OFF;
  }
  if (fk != 1) {
    if (fault) *fault = DB_FAULT_CORRUPT;
    return DB_ERR_FK_OFF;
  }
  return db_schema(db, mode, fault);
}

DbStatus db_open_fault(sqlite3 **out, const char *path, DbMode mode, DbFault *fault) {
  sqlite3 *db = NULL;
  DbStatus status = DB_ERR_OPEN;
  DbFault f = DB_FAULT_CORRUPT;
  int flags = mode == DB_OPEN_READ ? SQLITE_OPEN_READONLY : SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
  int rc;
  *out = NULL;
  rc = sqlite3_open_v2(path, &db, flags, NULL);
  if (rc == SQLITE_OK) {
    status = db_setup(db, mode, &f);
  } else {
    f = db_fault(rc);
  }
  if (fault) *fault = f;
  if (status != DB_OK) {
    sqlite3_close(db);
    return status;
  }
  *out = db;
  return DB_OK;
}

DbStatus db_open(sqlite3 **out, const char *path, DbMode mode) {
  return db_open_fault(out, path, mode, NULL);
}

const char *db_status_text(DbStatus status) {
  switch (status) {
    case DB_OK: return "ok";
    case DB_ERR_OPEN: return "open failed";
    case DB_ERR_PRAGMA: return "PRAGMA foreign_keys = ON failed";
    case DB_ERR_FK_OFF: return "foreign_keys does not read back 1";
    case DB_ERR_SCHEMA: return "schema failed";
    case DB_ERR_VERSION: return "unknown user_version";
  }
  return "unknown status";
}

void db_close(sqlite3 *db) {
  sqlite3_close(db);
}
