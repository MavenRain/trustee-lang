/* The codebase database (S3 U2, D-3, D-4). db_open opens or makes the
 * SQLite file, sets the busy timeout, runs PRAGMA foreign_keys = ON and
 * reads it back, and makes the schema of db/schema.h when user_version is
 * 0 (then user_version = 1). */
#ifndef TRUSTEE_DB_DB_H
#define TRUSTEE_DB_DB_H

#include "sqlite3.h"

#define DB_HASH_BYTES 32
#define DB_USER_VERSION 1
/* The wait in milliseconds for a lock before SQLITE_BUSY. */
#define DB_BUSY_MS 1000

/* DB_OPEN_WRITE opens or makes the file and makes the schema;
 * DB_OPEN_READ opens an existing file read-only and writes nothing. */
typedef enum {
  DB_OPEN_WRITE,
  DB_OPEN_READ
} DbMode;

typedef enum {
  DB_OK,
  DB_ERR_OPEN,
  DB_ERR_PRAGMA,
  DB_ERR_FK_OFF,
  DB_ERR_SCHEMA,
  DB_ERR_VERSION
} DbStatus;

/* The typed database I/O fault (D-4, E-4). */
typedef enum {
  DB_FAULT_OK,
  DB_FAULT_BUSY,
  DB_FAULT_FULL,
  DB_FAULT_CORRUPT
} DbFault;

/* Total map of the SQLite primary result code to DbFault (D-4). */
DbFault db_fault(int sqlite_code);
/* The text of FAULT: Ok, Busy, Full or Corrupt. */
const char *db_fault_text(DbFault fault);
/* Runs busy timeout, foreign_keys set and read-back, and schema check on
 * an open handle. *FAULT (if non-NULL) gets DB_FAULT_OK on DB_OK or the
 * mapped fault on error. */
DbStatus db_setup(sqlite3 *db, DbMode mode, DbFault *fault);
/* *OUT gets the handle on DB_OK and NULL on each other status. *FAULT (if
 * non-NULL) gets DB_FAULT_OK on DB_OK or the mapped fault on error. */
DbStatus db_open_fault(sqlite3 **out, const char *path, DbMode mode, DbFault *fault);
/* *OUT gets the handle on DB_OK and NULL on each other status. */
DbStatus db_open(sqlite3 **out, const char *path, DbMode mode);
/* The value of PRAGMA foreign_keys, or -1 when the read fails. */
int db_foreign_keys(sqlite3 *db);
/* The text of STATUS for a fault line. */
const char *db_status_text(DbStatus status);
void db_close(sqlite3 *db);

#endif
