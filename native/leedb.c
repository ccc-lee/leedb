/* leedb: a thin C shim between Lee's `@[extern_c]` and SQLite.
 *
 * `@[extern_c]` passes UInt64, Ptr (as uint64_t), String (const char *) and
 * Bool, so the shim speaks only those:
 *   - connections and statements are pointers (`Ptr` in Lee);
 *   - integers cross as 64-bit two's complement, reals as the double's bits;
 *   - text crosses as a NUL-terminated UTF-8 string;
 *   - blobs cross as lowercase hex text (no byte arrays over the FFI yet).
 *
 * Errors: every fallible call records the outcome; `leedb_error()` gives ""
 * after a success and SQLite's message after a failure.
 *
 * `lee build` compiles this file and links `-lsqlite3` (lee.toml [ffi] build).
 * `lee run` / `lee test` compile native/leedb_run.c, which defines
 * LEEDB_DLOPEN and includes this file: `lee run` compiles `.c` files with
 * `cc -shared` and no extra flags, so there SQLite is loaded with dlopen.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sqlite3.h>

/* ---------------------------------------------------------------- API table */

#define LEEDB_FUNCS(X)                                                      \
    X(int, sqlite3_open_v2, (const char *, sqlite3 **, int, const char *))  \
    X(int, sqlite3_close_v2, (sqlite3 *))                                   \
    X(int, sqlite3_exec, (sqlite3 *, const char *,                          \
                          int (*)(void *, int, char **, char **), void *,   \
                          char **))                                         \
    X(void, sqlite3_free, (void *))                                         \
    X(const char *, sqlite3_errmsg, (sqlite3 *))                            \
    X(const char *, sqlite3_errstr, (int))                                  \
    X(int, sqlite3_prepare_v2, (sqlite3 *, const char *, int,               \
                                sqlite3_stmt **, const char **))            \
    X(int, sqlite3_finalize, (sqlite3_stmt *))                              \
    X(int, sqlite3_step, (sqlite3_stmt *))                                  \
    X(sqlite3 *, sqlite3_db_handle, (sqlite3_stmt *))                       \
    X(int, sqlite3_bind_parameter_count, (sqlite3_stmt *))                  \
    X(int, sqlite3_bind_null, (sqlite3_stmt *, int))                        \
    X(int, sqlite3_bind_int64, (sqlite3_stmt *, int, sqlite3_int64))        \
    X(int, sqlite3_bind_double, (sqlite3_stmt *, int, double))              \
    X(int, sqlite3_bind_text, (sqlite3_stmt *, int, const char *, int,      \
                               void (*)(void *)))                           \
    X(int, sqlite3_bind_blob, (sqlite3_stmt *, int, const void *, int,      \
                               void (*)(void *)))                           \
    X(int, sqlite3_column_count, (sqlite3_stmt *))                          \
    X(const char *, sqlite3_column_name, (sqlite3_stmt *, int))             \
    X(int, sqlite3_column_type, (sqlite3_stmt *, int))                      \
    X(sqlite3_int64, sqlite3_column_int64, (sqlite3_stmt *, int))           \
    X(double, sqlite3_column_double, (sqlite3_stmt *, int))                 \
    X(const unsigned char *, sqlite3_column_text, (sqlite3_stmt *, int))    \
    X(const void *, sqlite3_column_blob, (sqlite3_stmt *, int))             \
    X(int, sqlite3_column_bytes, (sqlite3_stmt *, int))                     \
    X(int, sqlite3_changes, (sqlite3 *))                                    \
    X(sqlite3_int64, sqlite3_last_insert_rowid, (sqlite3 *))                \
    X(const char *, sqlite3_libversion, (void))

#ifdef LEEDB_DLOPEN
#include <dlfcn.h>

#define LEEDB_FIELD(ret, name, args) ret (*name) args;
static struct { LEEDB_FUNCS(LEEDB_FIELD) } api;
static int api_state; /* 0 not tried, 1 loaded, -1 failed */
static char api_why[512];

static bool api_load(void) {
    if (api_state) return api_state > 0;
    const char *names[] = {
        getenv("LEEDB_SQLITE"),
#ifdef __APPLE__
        "/usr/lib/libsqlite3.dylib", "libsqlite3.dylib",
#endif
        "libsqlite3.so.0", "libsqlite3.so", NULL,
    };
    void *h = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names && !h; i++)
        if (names[i]) h = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        const char *e = dlerror();
        snprintf(api_why, sizeof api_why,
                 "cannot load libsqlite3 (set LEEDB_SQLITE to its path): %s",
                 e ? e : "not found");
        api_state = -1;
        return false;
    }
#define LEEDB_SYM(ret, name, args)                                          \
    if (!(api.name = (ret(*) args)dlsym(h, #name))) {                       \
        snprintf(api_why, sizeof api_why, "libsqlite3 lacks %s", #name);    \
        api_state = -1;                                                     \
        return false;                                                       \
    }
    LEEDB_FUNCS(LEEDB_SYM)
    api_state = 1;
    return true;
}
#define SQ(f) (api.f)
#else
static bool api_load(void) { return true; }
static const char *api_why = "";
#define SQ(f) f
#endif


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
    set_error(db ? SQ(sqlite3_errmsg)(db) : SQ(sqlite3_errstr)(rc));
    return false;
}

/* "" after a success, else the message of the last failure. */
const char *leedb_error(void) { return last_error ? last_error : ""; }

/* A growable buffer for strings handed back to Lee (Lee copies them). */
static char *buf;
static size_t buf_cap;
static char *buf_reserve(size_t n) {
    if (n > buf_cap) {
        size_t c = buf_cap ? buf_cap : 256;
        while (c < n) c *= 2;
        char *b = realloc(buf, c);
        if (!b) return NULL;
        buf = b;
        buf_cap = c;
    }
    return buf;
}

/* -------------------------------------------------------------- connections */

const char *leedb_version(void) {
    if (!api_load()) return "";
    return SQ(sqlite3_libversion)();
}

/* A connection, or 0 (see leedb_error). */
uint64_t leedb_open(const char *path) {
    if (!api_load()) {
        set_error(api_why);
        return 0;
    }
    sqlite3 *db = NULL;
    int rc = SQ(sqlite3_open_v2)(path, &db,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                     SQLITE_OPEN_URI,
                                 NULL);
    if (!check(db, rc)) {
        if (db) SQ(sqlite3_close_v2)(db);
        return 0;
    }
    return (uint64_t)(uintptr_t)db;
}

void leedb_close(uint64_t db) {
    if (db && api_load()) SQ(sqlite3_close_v2)((sqlite3 *)(uintptr_t)db);
}

bool leedb_exec(uint64_t db, const char *sql) {
    sqlite3 *d = (sqlite3 *)(uintptr_t)db;
    int rc = SQ(sqlite3_exec)(d, sql, NULL, NULL, NULL);
    return check(d, rc);
}

uint64_t leedb_changes(uint64_t db) {
    return (uint64_t)SQ(sqlite3_changes)((sqlite3 *)(uintptr_t)db);
}

uint64_t leedb_last_insert_rowid(uint64_t db) {
    return (uint64_t)SQ(sqlite3_last_insert_rowid)((sqlite3 *)(uintptr_t)db);
}

/* --------------------------------------------------------------- statements */

/* One statement, or 0 (see leedb_error). Anything but white space and `;`
 * after the first statement is an error: scripts go to leedb_exec. */
uint64_t leedb_prepare(uint64_t db, const char *sql) {
    sqlite3 *d = (sqlite3 *)(uintptr_t)db;
    sqlite3_stmt *st = NULL;
    const char *tail = NULL;
    int rc = SQ(sqlite3_prepare_v2)(d, sql, -1, &st, &tail);
    if (!check(d, rc)) return 0;
    if (!st) {
        set_error("no SQL statement");
        return 0;
    }
    while (tail && *tail && (strchr(" \t\r\n;", *tail))) tail++;
    if (tail && *tail) {
        SQ(sqlite3_finalize)(st);
        set_error("more than one SQL statement (use exec for scripts)");
        return 0;
    }
    return (uint64_t)(uintptr_t)st;
}

void leedb_finalize(uint64_t st) {
    if (st) SQ(sqlite3_finalize)((sqlite3_stmt *)(uintptr_t)st);
}

uint64_t leedb_param_count(uint64_t st) {
    return (uint64_t)SQ(sqlite3_bind_parameter_count)(
        (sqlite3_stmt *)(uintptr_t)st);
}

#define STMT ((sqlite3_stmt *)(uintptr_t)st)
#define DB_OF SQ(sqlite3_db_handle)(STMT)

bool leedb_bind_null(uint64_t st, uint64_t i) {
    return check(DB_OF, SQ(sqlite3_bind_null)(STMT, (int)i));
}

bool leedb_bind_int(uint64_t st, uint64_t i, uint64_t v) {
    return check(DB_OF, SQ(sqlite3_bind_int64)(STMT, (int)i, (sqlite3_int64)v));
}

bool leedb_bind_real(uint64_t st, uint64_t i, uint64_t bits) {
    double x;
    memcpy(&x, &bits, sizeof x);
    return check(DB_OF, SQ(sqlite3_bind_double)(STMT, (int)i, x));
}

bool leedb_bind_text(uint64_t st, uint64_t i, const char *s) {
    return check(DB_OF,
                 SQ(sqlite3_bind_text)(STMT, (int)i, s, -1, SQLITE_TRANSIENT));
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* A blob given as hex text. */
bool leedb_bind_blob_hex(uint64_t st, uint64_t i, const char *hex) {
    size_t n = strlen(hex);
    if (n % 2) {
        set_error("blob: odd number of hex digits");
        return false;
    }
    unsigned char *b = malloc(n / 2 + 1);
    if (!b) {
        set_error("out of memory");
        return false;
    }
    for (size_t k = 0; k < n / 2; k++) {
        int h = hexval(hex[2 * k]), l = hexval(hex[2 * k + 1]);
        if (h < 0 || l < 0) {
            free(b);
            set_error("blob: not a hex digit");
            return false;
        }
        b[k] = (unsigned char)(h * 16 + l);
    }
    bool ok = check(DB_OF,
                    SQ(sqlite3_bind_blob)(STMT, (int)i, b, (int)(n / 2),
                                          SQLITE_TRANSIENT));
    free(b);
    return ok;
}

/* 1: a row is ready; 0: done; 2: error (see leedb_error). */
uint64_t leedb_step(uint64_t st) {
    int rc = SQ(sqlite3_step)(STMT);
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
    return (uint64_t)SQ(sqlite3_column_count)(STMT);
}

const char *leedb_column_name(uint64_t st, uint64_t i) {
    const char *s = SQ(sqlite3_column_name)(STMT, (int)i);
    return s ? s : "";
}

/* 1 integer, 2 real, 3 text, 4 blob, 5 null (SQLite's numbering). */
uint64_t leedb_column_type(uint64_t st, uint64_t i) {
    return (uint64_t)SQ(sqlite3_column_type)(STMT, (int)i);
}

uint64_t leedb_column_int(uint64_t st, uint64_t i) {
    return (uint64_t)SQ(sqlite3_column_int64)(STMT, (int)i);
}

uint64_t leedb_column_real(uint64_t st, uint64_t i) {
    double x = SQ(sqlite3_column_double)(STMT, (int)i);
    uint64_t bits;
    memcpy(&bits, &x, sizeof bits);
    return bits;
}

const char *leedb_column_text(uint64_t st, uint64_t i) {
    const unsigned char *s = SQ(sqlite3_column_text)(STMT, (int)i);
    return s ? (const char *)s : "";
}

const char *leedb_column_blob_hex(uint64_t st, uint64_t i) {
    const unsigned char *b = SQ(sqlite3_column_blob)(STMT, (int)i);
    int n = SQ(sqlite3_column_bytes)(STMT, (int)i);
    char *out = buf_reserve((size_t)n * 2 + 1);
    if (!out) return "";
    static const char digits[] = "0123456789abcdef";
    for (int k = 0; k < n; k++) {
        out[2 * k] = digits[b[k] >> 4];
        out[2 * k + 1] = digits[b[k] & 15];
    }
    out[2 * n] = 0;
    return out;
}
