/* `lee run` / `lee test` build this file with `cc -shared` and no extra flags,
 * so SQLite is loaded with dlopen; see leedb.c. */
#define LEEDB_DLOPEN 1
#include "leedb.c"
