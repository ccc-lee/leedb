/* leedb: a thin C shim between Lee's `@[extern_c]` and SQLite.
 *
 * `@[extern_c]` passes UInt64, Ptr (as uint64_t), String (const char *),
 * Bool and Array UInt8 (a pointer and a length; as a result, a malloc'ed
 * buffer with its length written through a last `uint64_t *`):
 *   - connections and statements are pointers (`Ptr` in Lee);
 *   - integers cross as 64-bit two's complement, reals as the double's bits;
 *   - text crosses as a NUL-terminated UTF-8 string, blobs as bytes.
 *
 * Errors: every fallible call records the outcome; `leedb_error()` gives ""
 * after a success and SQLite's message after a failure.
 *
 * lee.toml's [ffi] has `lee build` compile this file and link `-lsqlite3`,
 * and `lee run` / `lee test` compile it to a shared library with the same flag.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>



/* ------------------------------------------------------------------- errors */

static char *last_error; /* NULL or "" after success */

static void set_error(const char *msg) {
    free(last_error);
    last_error = strdup(msg ? msg : "unknown error");
}
static void clear_error(void) {
    if (last_error) last_error[0] = 0;
}

/* The outcome of a call that returned `rc` on connection `db`. */
static bool check(sqlite3 *db, int rc) {
    if (rc == SQLITE_OK || rc == SQLITE_ROW || rc == SQLITE_DONE) {
        clear_error();
        return true;
    }
    set_error(db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
    return false;
}

/* "" after a success, else the message of the last failure. */
const char *leedb_error(void) { return last_error ? last_error : ""; }

/* -------------------------------------------------------------- connections */

const char *leedb_version(void) {
    return sqlite3_libversion();
}

/* A connection, or 0 (see leedb_error). */
uint64_t leedb_open(const char *path) {
    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                     SQLITE_OPEN_URI,
                                 NULL);
    if (!check(db, rc)) {
        if (db) sqlite3_close_v2(db);
        return 0;
    }
    /* Standard SQL: "x" is always an identifier, never a string literal, so
     * a misspelt column is an error instead of a constant (SQLite 3.29+). */
#ifdef SQLITE_DBCONFIG_DQS_DML
    sqlite3_db_config(db, SQLITE_DBCONFIG_DQS_DML, 0, (int *)0);
    sqlite3_db_config(db, SQLITE_DBCONFIG_DQS_DDL, 0, (int *)0);
#endif
    return (uint64_t)(uintptr_t)db;
}

void leedb_close(uint64_t db) {
    if (db) sqlite3_close_v2((sqlite3 *)(uintptr_t)db);
}

bool leedb_exec(uint64_t db, const char *sql) {
    sqlite3 *d = (sqlite3 *)(uintptr_t)db;
    int rc = sqlite3_exec(d, sql, NULL, NULL, NULL);
    return check(d, rc);
}

uint64_t leedb_changes(uint64_t db) {
    return (uint64_t)sqlite3_changes((sqlite3 *)(uintptr_t)db);
}

uint64_t leedb_last_insert_rowid(uint64_t db) {
    return (uint64_t)sqlite3_last_insert_rowid((sqlite3 *)(uintptr_t)db);
}

/* --------------------------------------------------------------- statements */

/* One statement, or 0 (see leedb_error). Anything but white space and `;`
 * after the first statement is an error: scripts go to leedb_exec. */
uint64_t leedb_prepare(uint64_t db, const char *sql) {
    sqlite3 *d = (sqlite3 *)(uintptr_t)db;
    sqlite3_stmt *st = NULL;
    const char *tail = NULL;
    int rc = sqlite3_prepare_v2(d, sql, -1, &st, &tail);
    if (!check(d, rc)) return 0;
    if (!st) {
        set_error("no SQL statement");
        return 0;
    }
    while (tail && *tail && (strchr(" \t\r\n;", *tail))) tail++;
    if (tail && *tail) {
        sqlite3_finalize(st);
        set_error("more than one SQL statement (use exec for scripts)");
        return 0;
    }
    return (uint64_t)(uintptr_t)st;
}

void leedb_finalize(uint64_t st) {
    if (st) sqlite3_finalize((sqlite3_stmt *)(uintptr_t)st);
}

uint64_t leedb_param_count(uint64_t st) {
    return (uint64_t)sqlite3_bind_parameter_count(
        (sqlite3_stmt *)(uintptr_t)st);
}

#define STMT ((sqlite3_stmt *)(uintptr_t)st)
#define DB_OF sqlite3_db_handle(STMT)

bool leedb_bind_null(uint64_t st, uint64_t i) {
    return check(DB_OF, sqlite3_bind_null(STMT, (int)i));
}

bool leedb_bind_int(uint64_t st, uint64_t i, uint64_t v) {
    return check(DB_OF, sqlite3_bind_int64(STMT, (int)i, (sqlite3_int64)v));
}

bool leedb_bind_real(uint64_t st, uint64_t i, uint64_t bits) {
    double x;
    memcpy(&x, &bits, sizeof x);
    return check(DB_OF, sqlite3_bind_double(STMT, (int)i, x));
}

bool leedb_bind_text(uint64_t st, uint64_t i, const char *s) {
    return check(DB_OF,
                 sqlite3_bind_text(STMT, (int)i, s, -1, SQLITE_TRANSIENT));
}

bool leedb_bind_blob(uint64_t st, uint64_t i, const uint8_t *p, uint64_t len) {
    return check(DB_OF, sqlite3_bind_blob64(STMT, (int)i, len ? (const void *)p : "",
                                            (sqlite3_uint64)len, SQLITE_TRANSIENT));
}

/* 1: a row is ready; 0: done; 2: error (see leedb_error). */
uint64_t leedb_step(uint64_t st) {
    int rc = sqlite3_step(STMT);
    if (rc == SQLITE_ROW) {
        clear_error();
        return 1;
    }
    if (rc == SQLITE_DONE) {
        clear_error();
        return 0;
    }
    check(DB_OF, rc);
    return 2;
}

uint64_t leedb_column_count(uint64_t st) {
    return (uint64_t)sqlite3_column_count(STMT);
}

const char *leedb_column_name(uint64_t st, uint64_t i) {
    const char *s = sqlite3_column_name(STMT, (int)i);
    return s ? s : "";
}

/* 1 integer, 2 real, 3 text, 4 blob, 5 null (SQLite's numbering). */
uint64_t leedb_column_type(uint64_t st, uint64_t i) {
    return (uint64_t)sqlite3_column_type(STMT, (int)i);
}

uint64_t leedb_column_int(uint64_t st, uint64_t i) {
    return (uint64_t)sqlite3_column_int64(STMT, (int)i);
}

uint64_t leedb_column_real(uint64_t st, uint64_t i) {
    double x = sqlite3_column_double(STMT, (int)i);
    uint64_t bits;
    memcpy(&bits, &x, sizeof bits);
    return bits;
}

const char *leedb_column_text(uint64_t st, uint64_t i) {
    const unsigned char *s = sqlite3_column_text(STMT, (int)i);
    return s ? (const char *)s : "";
}

/* The bytes of a blob column, in a malloc'ed buffer that Lee frees. */
uint8_t *leedb_column_blob(uint64_t st, uint64_t i, uint64_t *out_len) {
    const void *b = sqlite3_column_blob(STMT, (int)i);
    int n = sqlite3_column_bytes(STMT, (int)i);
    uint8_t *out = malloc(n > 0 ? (size_t)n : 1);
    if (!out) {
        *out_len = 0;
        return NULL;
    }
    if (n > 0) memcpy(out, b, (size_t)n);
    *out_len = (uint64_t)n;
    return out;
}
