# leedb: SQLite for Lee

[English](README.md) | [繁體中文](README.tw.md)

SQLite databases from [Lee](https://github.com/ccc-lee/lee). A thin C shim (`native/leedb.c`) wraps the system's
`libsqlite3` through Lee's `@[extern_c]` FFI; the module `Sqlite` (`src/Sqlite.lee`) gives a small, safe API on top:
values, parameters, queries and errors that carry SQLite's own message. Lee itself is unchanged.

## Quick start

With `lee` (2.3 or later) and a C compiler:

```bash
lee test                          # the tests, on the VM
lee run examples/Books.lee        # the example on the VM
```

or as a native program:

```bash
lee build -o build/Books examples/Books.lee && ./build/Books
```

SQLite itself: on macOS `sqlite3.h` and `libsqlite3` come with the Command Line Tools SDK, nothing to install. On
Linux install the development package (Debian/Ubuntu `sudo apt install libsqlite3-dev`, Fedora
`sudo dnf install sqlite-devel`).

To use leedb from your own project:

```bash
lee add leedb --path ../leedb     # or --git https://github.com/ccc-lee/leedb
```

then `import leedb` (the module `Sqlite`). The `[ffi]` section of leedb's `lee.toml` comes along, so `lee build`,
`lee run` and `lee test` in your project find the shim by themselves.

## Example

```lean
import Sqlite

def main : IO Unit := do
  let db ← IO.ofExcept (← Sqlite.open ":memory:")      -- or a file path
  IO.ofExcept (← db.exec "CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, score REAL)")
  let _ ← IO.ofExcept (← db.run "INSERT INTO t (name, score) VALUES (?, ?)" [.text "lee", .real 9.5])
  let r ← IO.ofExcept (← db.query "SELECT id, name, score FROM t WHERE score > ?" [.int 5])
  for row in r.rows do
    IO.println (" | ".intercalate (row.toList.map toString))   -- 1 | lee | 9.5
  match ← db.query "SELECT nope FROM t" [] with
  | .ok _ => pure ()
  | .error e => IO.println s!"error: {e}"                      -- error: no such column: nope
  db.close
```

`examples/Books.lee` is a fuller one: two tables, inserts inside a transaction, a join and an aggregate, Unicode text.

## API (`namespace Sqlite`)

| | |
|---|---|
| `inductive Value` | `null`, `int (i : Int)`, `real (x : Float)`, `text (s : String)`, `blob (b : Array UInt8)`; `deriving BEq, Repr, Inhabited`; `ToString`; `int?`, `real?`, `text?`, `blob?`, `isNull` |
| `structure Result` | `columns : Array String`, `rows : Array (Array Value)` |
| `Sqlite.open path : IO (Except IO.Error Db)` | opens or creates a database; `":memory:"` is a new in-memory one; `file:` URIs work |
| `db.exec sql : IO (Except IO.Error Unit)` | a script: several statements separated by `;`, no parameters |
| `db.run sql ps : IO (Except IO.Error Nat)` | one statement with `?` parameters; the number of rows it changed |
| `db.query sql ps : IO (Except IO.Error Result)` | one statement with `?` parameters; column names and rows |
| `db.transaction body` | `BEGIN`, then `COMMIT` if `body` returns `.ok`, else `ROLLBACK` |
| `db.lastInsertRowid : IO Int` | the rowid of the last insert on this connection |
| `db.close : IO Unit` | closes the connection |
| `Sqlite.version : IO String` | the SQLite library's version |

- **Parameters** are `?`, `?1`, `?2`, … and are given in order as a `List Value`, so values never need quoting. Giving
  more or fewer than the statement takes is an error.
- **Errors** are `IO.Error`s whose text (`toString e`) is SQLite's message, such as `near "CREAT": syntax error` or
  `UNIQUE constraint failed: t.name`. A failed statement leaves the connection usable.
- `run` and `query` take exactly one statement (trailing `;` and white space are fine); scripts go to `exec`.
- **Integers** are 64-bit two's complement on both sides (`-9223372036854775808` … `9223372036854775807`); larger ones
  wrap. **Reals** cross as the double's 64 bits, so they come back exactly.
- **Text** is UTF-8 and may hold any character except NUL (C strings carry it across).
- **Blobs** come back as `Array UInt8`.

## How it works

`@[extern_c]` functions take `UInt64`, `Ptr`, `String` and `Bool`, so the shim speaks only those: connections and
prepared statements are `Ptr`s, integers and reals cross as 64-bit words, text as strings, and blobs as hex text
(`@[extern_c]` has no byte arrays yet). Every fallible C call records its outcome, and `leedb_error()` returns `""` or
SQLite's message, which the Lee side turns into `Except IO.Error`.

`lee.toml` tells Lee how to find the shim:

```toml
[ffi]
build = ["native/leedb.c", "-lsqlite3"]   # lee build: compiled into the program, libsqlite3 linked
run = ["native/leedb_run.c"]              # lee run / lee test: compiled to a shared library and loaded
```

`lee run` compiles `.c` files without extra link flags, so `native/leedb_run.c` builds the same shim with
`LEEDB_DLOPEN`, which loads `libsqlite3` with `dlopen` (`/usr/lib/libsqlite3.dylib` on macOS, `libsqlite3.so.0` on
Linux; set `LEEDB_SQLITE` to another path if needed).

## Tests

```bash
lee test
```

- `tests/Basic.lee`: a value of every kind through `?` parameters and back (NULL, zero, negative, the 64-bit limits,
  `0.1`, huge and subnormal reals, empty text, quotes, Chinese and emoji, empty and binary blobs), exact round trip,
  numbered parameters.
- `tests/Errors.lee`: messages for bad SQL, a missing table, constraints, wrong parameter counts, several statements,
  an unopenable file; transactions by `exec` (`BEGIN`/`COMMIT`/`ROLLBACK`) and by `db.transaction`; rows changed by
  `UPDATE` and `DELETE`.

The same files also build natively (`lee build -o build/Basic tests/Basic.lee && ./build/Basic`) and print the same.

## Requests to Lee

What would make leedb simpler is in [doc/lee-requests.md](doc/lee-requests.md): byte arrays over `@[extern_c]` (for
blobs) and link flags for `.c` files in `[ffi] run` (to drop the dlopen variant).

## License

MIT
