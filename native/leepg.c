/* leepg: a thin C shim between Lee's `@[extern_c]` and PostgreSQL's libpq.
 *
 * libpq is loaded with dlopen when the first connection is made, so leedb
 * builds and runs without it (and without its headers); connecting then
 * reports that libpq is missing. The few libpq functions used are declared
 * here: their C interface has been stable for decades.
 *
 * Values cross as for leedb.c: connections, parameter lists and results are
 * pointers; integers are 64-bit two's complement, reals the double's bits,
 * text NUL-terminated UTF-8, blobs byte arrays. Parameters go to the server
 * as text (integers, reals, text) or binary (blobs); results come back as
 * text and are converted here by column type (bool, int2/4/8, oid ->
 * integer; float4/8, numeric -> real; bytea -> blob; the rest -> text).
 *
 * Errors: `leepg_error()` gives "" after a success, else the message.
 */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dlfcn.h>

typedef struct pg_conn PGconn;
typedef struct pg_result PGresult;
typedef unsigned int Oid;
typedef void (*PQnoticeProcessor)(void *arg, const char *message);

#define CONNECTION_OK 0
#define PGRES_COMMAND_OK 1
#define PGRES_TUPLES_OK 2

#define LEEPG_FUNCS(X)                                                        \
    X(PGconn *, PQconnectdb, (const char *))                                  \
    X(int, PQstatus, (const PGconn *))                                        \
    X(char *, PQerrorMessage, (const PGconn *))                               \
    X(void, PQfinish, (PGconn *))                                             \
    X(PQnoticeProcessor, PQsetNoticeProcessor, (PGconn *, PQnoticeProcessor, void *)) \
    X(PGresult *, PQexec, (PGconn *, const char *))                           \
    X(PGresult *, PQexecParams, (PGconn *, const char *, int, const Oid *,    \
                                 const char *const *, const int *,            \
                                 const int *, int))                           \
    X(int, PQresultStatus, (const PGresult *))                                \
    X(char *, PQresultErrorMessage, (const PGresult *))                       \
    X(char *, PQresultErrorField, (const PGresult *, int))                    \
    X(int, PQntuples, (const PGresult *))                                     \
    X(int, PQnfields, (const PGresult *))                                     \
    X(char *, PQfname, (const PGresult *, int))                               \
    X(Oid, PQftype, (const PGresult *, int))                                  \
    X(char *, PQgetvalue, (const PGresult *, int, int))                       \
    X(int, PQgetisnull, (const PGresult *, int, int))                         \
    X(char *, PQcmdTuples, (PGresult *))                                      \
    X(void, PQclear, (PGresult *))                                            \
    X(unsigned char *, PQunescapeBytea, (const unsigned char *, size_t *))    \
    X(void, PQfreemem, (void *))

#define LEEPG_FIELD(ret, name, args) ret (*name) args;
static struct { LEEPG_FUNCS(LEEPG_FIELD) } pq;
static int pq_state; /* 0 not tried, 1 loaded, -1 failed */

/* ------------------------------------------------------------------- errors */

static char *last_error;

static void set_error(const char *msg) {
    free(last_error);
    last_error = strdup(msg ? msg : "unknown error");
    /* libpq messages end with a newline: drop it. */
    size_t n = strlen(last_error);
    while (n && (last_error[n - 1] == '\n' || last_error[n - 1] == ' ')) last_error[--n] = 0;
    /* One line: "\n\t" (a continuation) becomes " ", another "\n" "; ". */
    char *out = malloc(2 * n + 1), *o = out;
    if (!out) return;
    for (const char *q = last_error; *q; q++) {
        if (*q == '\n' && q[1] == '\t') { *o++ = ' '; q++; }
        else if (*q == '\n') { *o++ = ';'; *o++ = ' '; }
        else *o++ = *q;
    }
    *o = 0;
    free(last_error);
    last_error = out;
}
static void clear_error(void) {
    if (last_error) last_error[0] = 0;
}

const char *leepg_error(void) { return last_error ? last_error : ""; }

static bool pq_load(void) {
    if (pq_state) {
        if (pq_state < 0) set_error("libpq not found (install PostgreSQL's client library, or set LEEDB_LIBPQ to its path)");
        return pq_state > 0;
    }
    const char *names[] = {
        getenv("LEEDB_LIBPQ"),
#ifdef __APPLE__
        "libpq.5.dylib",
        "/opt/homebrew/opt/libpq/lib/libpq.5.dylib",
        "/opt/homebrew/lib/libpq.5.dylib",
        "/usr/local/opt/libpq/lib/libpq.5.dylib",
        "/usr/local/lib/libpq.5.dylib",
        "/Applications/Postgres.app/Contents/Versions/latest/lib/libpq.5.dylib",
#endif
        "libpq.so.5", "libpq.so", NULL,
    };
    void *h = NULL;
    for (size_t i = 0; i < sizeof names / sizeof *names && !h; i++)
        if (names[i]) h = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        pq_state = -1;
        return pq_load();
    }
#define LEEPG_SYM(ret, name, args)                                            \
    if (!(pq.name = (ret(*) args)dlsym(h, #name))) {                          \
        set_error("libpq lacks " #name);                                      \
        pq_state = -1;                                                        \
        return false;                                                         \
    }
    LEEPG_FUNCS(LEEPG_SYM)
    pq_state = 1;
    return true;
}

static void quiet(void *arg, const char *message) { (void)arg; (void)message; }

/* -------------------------------------------------------------- connections */

/* A connection for a libpq connection string ("host=… dbname=…" or a
 * "postgresql://…" URI), or 0 (see leepg_error). */
uint64_t leepg_connect(const char *conninfo) {
    if (!pq_load()) return 0;
    PGconn *c = pq.PQconnectdb(conninfo);
    if (!c) {
        set_error("out of memory");
        return 0;
    }
    if (pq.PQstatus(c) != CONNECTION_OK) {
        set_error(pq.PQerrorMessage(c));
        pq.PQfinish(c);
        return 0;
    }
    pq.PQsetNoticeProcessor(c, quiet, NULL); /* no NOTICE lines on stderr */
    clear_error();
    return (uint64_t)(uintptr_t)c;
}

void leepg_close(uint64_t c) {
    if (c && pq_state > 0) pq.PQfinish((PGconn *)(uintptr_t)c);
}

/* --------------------------------------------------------------- parameters */

typedef struct {
    int n, cap;
    char **values;
    int *lengths, *formats;
} Params;

uint64_t leepg_params_new(void) {
    return (uint64_t)(uintptr_t)calloc(1, sizeof(Params));
}

static void push(Params *p, char *v, int len, int fmt) {
    if (p->n == p->cap) {
        int c = p->cap ? 2 * p->cap : 8;
        p->values = realloc(p->values, c * sizeof *p->values);
        p->lengths = realloc(p->lengths, c * sizeof *p->lengths);
        p->formats = realloc(p->formats, c * sizeof *p->formats);
        p->cap = c;
    }
    p->values[p->n] = v;
    p->lengths[p->n] = len;
    p->formats[p->n] = fmt;
    p->n++;
}

#define PARAMS ((Params *)(uintptr_t)ps)

void leepg_param_null(uint64_t ps) { push(PARAMS, NULL, 0, 0); }

void leepg_param_int(uint64_t ps, uint64_t v) {
    char buf[32];
    snprintf(buf, sizeof buf, "%lld", (long long)(int64_t)v);
    push(PARAMS, strdup(buf), 0, 0);
}

void leepg_param_real(uint64_t ps, uint64_t bits) {
    double x;
    memcpy(&x, &bits, sizeof x);
    char buf[40];
    if (isnan(x)) strcpy(buf, "NaN");
    else if (isinf(x)) strcpy(buf, x > 0 ? "Infinity" : "-Infinity");
    else snprintf(buf, sizeof buf, "%.17g", x);
    push(PARAMS, strdup(buf), 0, 0);
}

void leepg_param_text(uint64_t ps, const char *s) { push(PARAMS, strdup(s), 0, 0); }

void leepg_param_blob(uint64_t ps, const uint8_t *b, uint64_t len) {
    char *v = malloc(len ? len : 1);
    if (len) memcpy(v, b, len);
    push(PARAMS, v, (int)len, 1);
}

static void params_free(Params *p) {
    if (!p) return;
    for (int i = 0; i < p->n; i++) free(p->values[i]);
    free(p->values);
    free(p->lengths);
    free(p->formats);
    free(p);
}

/* ------------------------------------------------------------------ queries */

static PGresult *checked(PGconn *c, PGresult *r) {
    if (!r) {
        set_error(pq.PQerrorMessage(c));
        return NULL;
    }
    int st = pq.PQresultStatus(r);
    if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
        /* One line, as SQLite's: the primary message, then the detail
         * ("Key (name)=(Ann) already exists.") if any; not the LINE/HINT
         * lines of PQresultErrorMessage. */
        const char *m = pq.PQresultErrorField(r, 'M'); /* PG_DIAG_MESSAGE_PRIMARY */
        const char *d = pq.PQresultErrorField(r, 'D'); /* PG_DIAG_MESSAGE_DETAIL */
        if (!m || !*m) m = pq.PQresultErrorMessage(r);
        if (!m || !*m) {
            set_error("the statement failed (an empty query?)");
        } else if (d && *d) {
            size_t n = strlen(m) + strlen(d) + 4;
            char *buf = malloc(n);
            if (buf) snprintf(buf, n, "%s (%s)", m, d);
            set_error(buf ? buf : m);
            free(buf);
        } else {
            set_error(m);
        }
        pq.PQclear(r);
        return NULL;
    }
    clear_error();
    return r;
}

/* One statement with parameters `ps` (consumed; 0 for none): a result, or 0. */
uint64_t leepg_exec(uint64_t conn, const char *sql, uint64_t ps) {
    PGconn *c = (PGconn *)(uintptr_t)conn;
    Params *p = PARAMS;
    PGresult *r = pq.PQexecParams(c, sql, p ? p->n : 0, NULL,
                                  p ? (const char *const *)p->values : NULL,
                                  p ? p->lengths : NULL, p ? p->formats : NULL, 0);
    params_free(p);
    return (uint64_t)(uintptr_t)checked(c, r);
}

/* A script of statements without parameters. */
bool leepg_exec_script(uint64_t conn, const char *sql) {
    PGconn *c = (PGconn *)(uintptr_t)conn;
    PGresult *r = checked(c, pq.PQexec(c, sql));
    if (!r) return false;
    pq.PQclear(r);
    return true;
}

#define RES ((PGresult *)(uintptr_t)res)

uint64_t leepg_nrows(uint64_t res) { return (uint64_t)pq.PQntuples(RES); }
uint64_t leepg_ncols(uint64_t res) { return (uint64_t)pq.PQnfields(RES); }
const char *leepg_fname(uint64_t res, uint64_t c) {
    const char *s = pq.PQfname(RES, (int)c);
    return s ? s : "";
}

/* The number of rows an INSERT, UPDATE or DELETE changed. */
uint64_t leepg_changes(uint64_t res) {
    const char *s = pq.PQcmdTuples(RES);
    return s && *s ? strtoull(s, NULL, 10) : 0;
}

void leepg_clear(uint64_t res) {
    if (res) pq.PQclear(RES);
}

/* 0 null, 1 integer, 2 real, 3 text, 4 blob. */
uint64_t leepg_kind(uint64_t res, uint64_t r, uint64_t c) {
    if (pq.PQgetisnull(RES, (int)r, (int)c)) return 0;
    switch (pq.PQftype(RES, (int)c)) {
    case 16: case 20: case 21: case 23: case 26: return 1; /* bool, int8, int2, int4, oid */
    case 700: case 701: return 2;                          /* float4, float8 */
    case 1700: {                                           /* numeric: */
        /* a whole number that fits 64 bits (sum, count over bigint) is an
         * integer, exactly as SQLite gives it; anything else a real. */
        const char *s = pq.PQgetvalue(RES, (int)r, (int)c);
        const char *q = (*s == '-') ? s + 1 : s;
        size_t len = strlen(q);
        if (len == 0 || len > 19 || q[strspn(q, "0123456789")]) return 2;
        if (len == 19 && strcmp(q, *s == '-' ? "9223372036854775808" : "9223372036854775807") > 0) return 2;
        return 1;
    }
    case 17: return 4;                                     /* bytea */
    default: return 3;
    }
}

uint64_t leepg_get_int(uint64_t res, uint64_t r, uint64_t c) {
    const char *s = pq.PQgetvalue(RES, (int)r, (int)c);
    if (pq.PQftype(RES, (int)c) == 16) return s[0] == 't';
    return (uint64_t)strtoll(s, NULL, 10);
}

uint64_t leepg_get_real(uint64_t res, uint64_t r, uint64_t c) {
    const char *s = pq.PQgetvalue(RES, (int)r, (int)c);
    double x = strtod(s, NULL); /* also reads NaN, Infinity, -Infinity */
    uint64_t bits;
    memcpy(&bits, &x, sizeof bits);
    return bits;
}

const char *leepg_get_text(uint64_t res, uint64_t r, uint64_t c) {
    return pq.PQgetvalue(RES, (int)r, (int)c);
}

uint8_t *leepg_get_blob(uint64_t res, uint64_t r, uint64_t c, uint64_t *out_len) {
    size_t n = 0;
    unsigned char *b = pq.PQunescapeBytea(
        (const unsigned char *)pq.PQgetvalue(RES, (int)r, (int)c), &n);
    uint8_t *out = malloc(n ? n : 1);
    if (b && n) memcpy(out, b, n);
    if (b) pq.PQfreemem(b);
    *out_len = b ? n : 0;
    return out;
}
