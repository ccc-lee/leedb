# leedb: databases for Lee: SQLite, PostgreSQL, a query builder and full-text search

[English](README.md) | [繁體中文](README.tw.md)

Databases for [Lee](https://github.com/ccc-lee/lee) programs, through Lee's `@[extern_c]` FFI (Lee itself is unchanged):

- **`Sqlite`** (`src/Sqlite.lee`): SQLite databases. A thin C shim (`native/leedb.c`) wraps the system's `libsqlite3`;
  the API gives values, `?` parameters, queries, transactions and errors that carry SQLite's own message.
- **`Search`** (`src/Search.lee`): a full-text search engine on [tantivy](https://github.com/quickwit-oss/tantivy)
  (Rust, Lucene-like). A C-ABI layer (`native/fts`) wraps it; the API gives schemas, documents, ranked queries in
  tantivy's query language, snippets, deletes and commits, on disk or in memory. Chinese, Japanese and Korean text is
  searchable out of the box (each CJK character is a term, a multi-character query is a phrase).
- **`Sql`** (`src/Sql.lee`): a query builder with a chained API (`Sql.from "users" |>.filter … |>.join … |>.orderBy …`)
  and a light object-relational mapping (`FromRow`/`ToRow` instances turn rows into your structures and back). Queries
  are rendered for the connection's dialect (SQLite, PostgreSQL, MySQL) and run through a backend-neutral `Sql.Conn`.
- **`Postgres`** (`src/Postgres.lee`): PostgreSQL connections through libpq (`native/leepg.c`), raw or as a `Sql.Conn`.
- **`Database`** (`src/Database.lee`): `Database.connect "sqlite:app.db"` or `"postgres://…"`: the backend is chosen by
  the URL, and the same program runs on either.

## Quick start

With `lee` (2.13 or later) and a C compiler, SQLite works at once:

```bash
lee run examples/Books.lee        # the SQLite example on the VM
```

Full-text search also needs Rust (`cargo`), once:

```bash
sh native/build.sh                # the tantivy layer (downloads tantivy from crates.io, ~2 min)
lee run examples/DocSearch.lee    # the search example: this repository's Markdown, searched
lee test                          # every test, on the VM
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

then `import leedb` (the module `Sqlite`), `import leedb.Sql`, `import leedb.Database`, `import leedb.Postgres` or
`import leedb.Search`. The `[ffi]` section of leedb's `lee.toml` comes
along, so `lee build`, `lee run` and `lee test` in your project find the native code by themselves. For `Search`, run
`sh native/build.sh` in leedb once first; until then the tantivy library is skipped (`optional = true` in leedb's
`[ffi]`), `Sqlite` works, and a call into `Search` reports the missing function. The executables `lee build` makes are
self-contained (tantivy is linked statically, and only into programs that use `Search`).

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

## SQLite API (`namespace Sqlite`)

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

## Full-text search (`namespace Search`)

```lean
import Search

def main : IO Unit := do
  let idx ← IO.ofExcept (← Search.create "" [.string "id", .text "title", .text "body", .int "year"])  -- "" : in memory
  IO.ofExcept (← idx.add [("id", .text "1"), ("title", .text "Lee 語言"),
                          ("body", .text "依值型別的程式語言，證明與程式並存。"), ("year", .int 2026)])
  IO.ofExcept (← idx.add [("id", .text "2"), ("title", .text "tantivy"),
                          ("body", .text "A full-text search engine library in Rust."), ("year", .int 2016)])
  IO.ofExcept (← idx.commit)                                           -- changes become searchable
  let hits ← IO.ofExcept (← idx.searchSnippets "證明 OR search" 10 "body")
  for h in hits do
    IO.println s!"{h.text? "id"} {Search.plainSnippet h.snippet "[" "]"}"
  -- (some 1) 依值型別的程式語言，[證明]與程式並存
  -- (some 2) A full-text [search] engine library in Rust
  idx.close
```

| | |
|---|---|
| `structure Field` | `Field.text name` (words; the `cjk` tokenizer), `Field.textWith name tokenizer` (`cjk`, `default`, `en_stem`, `whitespace`, `raw`), `Field.string name` (an exact value: ids, tags), `Field.int name`, `Field.real name`; all stored and searchable; `f.storedOnly` |
| `inductive Value` | `text (s : String)`, `int (i : Int)`, `real (x : Float)`; a `Doc` is `List (String × Value)` (a field may repeat) |
| `Search.create dir fields` | a new index in directory `dir` (created if missing), or in memory when `dir` is `""` |
| `Search.openDir dir`, `Search.openOrCreate dir fields` | an existing index (with its stored schema), or open-or-create |
| `idx.add doc`, `idx.addAll docs` | adds documents |
| `idx.delete field value`, `idx.deleteAll` | deletes the documents with that term (an exact `string` value, a word, an integer) |
| `idx.commit`, `idx.rollback` | makes changes durable and searchable, or drops them |
| `idx.search q n`, `idx.searchAll q n` | the best `n` hits (any word / every word must match) |
| `idx.searchSnippets q n field` | the same, each hit with an HTML snippet of `field` (`<b>` around matches); `Search.plainSnippet` makes it plain text |
| `idx.run query` | full control: `{ Search.Query.of q n with fields := ["title"], offset := 20, all := true, snippet := "body" }` |
| `idx.count q`, `idx.numDocs`, `idx.fields`, `idx.close` | counting, the schema, closing (uncommitted changes are dropped) |
| `structure Hit` | `score : Float` (higher is better), `doc : Doc` (the stored fields), `snippet`; `h.get? f`, `h.text? f`, `h.int? f`, `h.getAll f` |

Queries use [tantivy's query language](https://docs.rs/tantivy/latest/tantivy/query/struct.QueryParser.html):
`word other` (either), `+must -mustnot`, `a AND b`, `a OR b`, `NOT a`, `"an exact phrase"`, `title:word`,
`year:[2000 TO 2010]`, `year:-5`, `word^2` (boost). Without a field, words are looked up in every searchable text field.
Results are ranked by BM25. Changes become visible at `commit`. Errors are `IO.Error`s with tantivy's message
(`Syntax Error: title:(unclosed`, `Field does not exist: 'nofield'`).

The `cjk` tokenizer, the default for text fields, cuts text into words of letters and digits (lowercased), and each
Han, Kana or Hangul character into a term of its own, so `檢索` finds the phrase 檢索 in `全文檢索引擎` with no
dictionary, and snippets highlight `<b>檢索</b>` as one piece.

## Query builder and ORM (`namespace Sql`, `Database`)

Why a query builder with light mapping rather than a full ORM: Lee has no reflection and no `deriving` for your own
classes, so an ORM could not map structures to tables by itself, while a builder keeps SQL's way of thinking, never
puts values into SQL text (every value is a parameter), and composes as ordinary functions. On top of it, two small
classes give the ORM part: write `FromRow` and `ToRow` once per structure, then query and insert structures.

```lean
import Database
open Sql

structure User where
  id : Int
  name : String
  age : Nat

instance : FromRow User where
  fromRow r := do
    let id ← r.int "id"
    let name ← r.text "name"
    let age ← r.nat "age"
    return ⟨id, name, age⟩

instance : ToRow User where
  toRow u := [("name", .text u.name), ("age", .int (Int.ofNat u.age))]

def main (args : List String) : IO Unit := do
  let c ← IO.ofExcept (← Database.connect (args.headD "sqlite::memory:"))   -- or "postgres://me@localhost/app"
  IO.ofExcept (← c.createTable "users" [Column.id "id", (Column.text "name").notNull.unique, Column.integer "age"])
  let id ← IO.ofExcept (← c.insertRow "users" "id" (⟨0, "Ann", 31⟩ : User))
  let adults ← IO.ofExcept (← c.fetchAs User (Sql.from "users" |>.filter (col "age" >=. 18) |>.orderBy (col "name")))
  for u in adults do IO.println s!"{u.id} {u.name} {u.age}"                -- 1 Ann 31
  let n ← IO.ofExcept (← c.execute (Sql.update "users" [("age", col "age" +. 1)] |>.filter (col "id" =. int id)))
  IO.println s!"{n} updated"                                                 -- 1 updated
  c.close
```

| | |
|---|---|
| `Sql.from t`, `Sql.fromAs t a` | a SELECT, refined with `.select [cols]`, `.distinct`, `.filter cond` (several are ANDed), `.join t on`, `.leftJoin t on`, `.joinAs`/`.leftJoinAs t a on`, `.crossJoin t`, `.groupBy [es]`, `.having cond`, `.orderBy e`, `.orderByDesc e`, `.limit n`, `.offset n`, `.page k size` |
| expressions | `col "t.c"`, `int`, `real`, `str`, `blob`, `bool`, `null`, `val v`, numerals; `=.` `<>.` `<.` `<=.` `>.` `>=.` `~.` (LIKE) `&&.` `\|\|.` `+.` `-.` `*.` `/.` `++.` (concatenation); `isNull`, `isNotNull`, `isIn e [..]`, `notIn`, `between`, `not`, `allOf`, `anyOf`; `count`, `countAll`, `sum`, `avg`, `min`, `max`, `lower`, `upper`, `length`, `coalesce`, `fn name args`; `e.as "name"`; `raw "sql with ?" [values]` for the rest |
| `insertInto t [(c, e)]`, `insertRows t cols rows` | INSERT; `.orIgnore`, `.upsert [keys]` (`ON CONFLICT … DO UPDATE` / MySQL `ON DUPLICATE KEY`), `.returning [cols]` |
| `Sql.update t [(c, e)]`, `Sql.deleteFrom t` | UPDATE (`.set c e`) and DELETE, with `.filter cond` (without one: every row) |
| `Column.id`, `.integer`, `.text`, `.real`, `.blob`, `.bool`, `.any` | columns for `c.createTable`, with `.primaryKey`, `.notNull`, `.unique`, `.default v`, `.references t c`, `.referencesCascade t c`, `.check sql`; types and auto-numbered keys rendered per dialect |
| `Sql.Conn` | `c.fetch q` (columns and rows), `c.fetchRows`, `c.fetchOne`, `c.fetchValue`, `c.fetchAs T q`, `c.execute q` (rows changed), `c.fetchInsert`, `c.insert t x`, `c.insertRow t key x` (the new key), `c.updateRow t x cond`, `c.createTable`, `c.dropTable`, `c.transaction body`, `c.exec script`, `c.close`, `c.dialect` |
| `Row` | `r.get? c`, `r.int? c`, `r.real? c`, `r.text? c`; for `FromRow`: `r.int c`, `r.nat c`, `r.real c`, `r.text c`, `r.bool c`, `r.opt c Row.text` (NULL as `none`); errors say whether the column is missing or of another type |
| `toSql dialect q` | the SQL text and parameters, to look at or to run yourself |
| `Database.connect url` | `sqlite::memory:`, `sqlite:app.db`, `sqlite:///abs/path.db`, `postgres://…` / `postgresql://…` |

The same query in three dialects (`tests/SqlRender.lee` has many more):

```text
SELECT "name" FROM "users" WHERE ("age" >= ?) LIMIT ? OFFSET ?        -- SQLite
SELECT "name" FROM "users" WHERE ("age" >= $1) LIMIT $2 OFFSET $3     -- PostgreSQL
SELECT `name` FROM `users` WHERE (`age` >= ?) LIMIT ? OFFSET ?        -- MySQL
```

Backends: SQLite is built in. PostgreSQL needs libpq at run time only (macOS `brew install libpq`, Debian/Ubuntu
`apt install libpq5`, or `LEEDB_LIBPQ=/path/to/libpq`): leedb compiles and links without it, and connecting reports
when it is missing. PostgreSQL values: bool and integers come back as `.int`, `real`/`double` as `.real`, `numeric` as
`.int` when it is a whole number that fits 64 bits (so `sum` and `count` give integers on both backends) and `.real`
otherwise, `bytea` as `.blob`, everything else as `.text`. PostgreSQL errors are one line, like SQLite's: the message,
then the detail in parentheses (`duplicate key value violates unique constraint "users_name_key" (Key (name)=(Ann)
already exists.)`). MySQL is a dialect only for now (the SQL renders; there is no MySQL
connection yet). SQLite connections opened by `Database.connect` enforce foreign keys, and every SQLite connection
treats `"x"` strictly as an identifier, so a misspelt column is an error (`no such column: "nope"`) rather than a
string. Note that `|>.where` does not parse in Lee (a keyword), so the method is `filter`; `(q).where c` works too.

`examples/Shop.lee` runs the same shop (tables, structures, a transaction, joins, aggregates, `HAVING`) on whatever
URL it is given: `lee run examples/Shop.lee`, `lee run examples/Shop.lee sqlite:build/shop.db`,
`lee run examples/Shop.lee postgresql://me@localhost/shop`.

## How it works

`@[extern_c]` functions take `UInt64`, `Ptr`, `String`, `Bool` and `Array UInt8`, so the shim speaks only those:
connections and prepared statements are `Ptr`s, integers and reals cross as 64-bit words, text as strings, and blobs
as byte arrays (a pointer and a length into C; a `malloc`ed buffer back, which Lee copies and frees). Every fallible C
call records its outcome, and `leedb_error()` returns `""` or SQLite's message, which the Lee side turns into
`Except IO.Error`.

The search layer (`native/fts/src/lib.rs`) is a Rust crate built as both a static library and a shared one. It
follows the same rules: indexes, schema builders, documents and hit lists are `Ptr`s; numbers cross as 64-bit words;
`leefts_error()` gives `""` or tantivy's message. A search returns a hit list that Lee reads field by field, so
values come back exactly. `sh native/build.sh` copies the libraries to `native/lib/` (`libleefts.a` for
`lee build`; `libleefts.so` for `lee run`: a `.dylib` on macOS under that name, which `dlopen` accepts).

The PostgreSQL shim (`native/leepg.c`) declares the few libpq functions it uses and loads libpq with `dlopen` at the
first connection; parameters go to the server as text (binary for blobs), and results are converted by column type.

`lee.toml` tells Lee where all of it is:

```toml
[ffi]
build = ["native/leedb.c", "native/leepg.c", "-lsqlite3", "native/lib/libleefts.a", "-ldl", "-lm"]   # lee build
run = ["native/leedb.c", "native/leepg.c", "-lsqlite3", "-ldl", "native/lib/libleefts.so"]           # lee run / test
optional = true                                                                     # skip files not built yet
```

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
- `tests/SqlRender.lee`: the builder's SQL in SQLite, PostgreSQL and MySQL: quoting, placeholders, joins, grouping,
  limits and offsets, concatenation, empty `IN`, raw SQL, odd identifiers, insert-or-ignore, upserts with `RETURNING`,
  multi-row inserts, updates, deletes, `CREATE TABLE` with every column type and constraint, indexes.
- `tests/Orm.lee`: the builder and mapping end to end on SQLite via `Database.connect`: structures inserted and read
  back (`Option` and `Bool` fields), joins with aggregates and `HAVING`, `LIKE` and `IN`, `fetchOne`, `fetchValue`,
  pages, updates, upsert, insert-or-ignore, a failed transaction rolled back, `ON DELETE CASCADE`, foreign-key and
  unknown-column errors, mapping errors, unknown URLs.
- `tests/FullText.lee`: English and Chinese documents; case, any/every word, CJK phrases, fields, exact strings,
  integer ranges (negative too), negation, phrases, counts, offsets, multi-valued fields, ranking, snippets, deletes,
  commit and rollback, error messages, an index on disk closed and reopened.

`pgtest/Pg.lee` tests the PostgreSQL backend against a real server; `lee test` leaves it out, since it needs one.
`sh pgtest/run.sh` creates a throwaway cluster in `build/pgdata` on port 54329 (PostgreSQL's `initdb` and `pg_ctl` on
`PATH`, or Homebrew's `postgresql@18`), runs the test with `lee run` and as a `lee build` executable, and stops the
server; with `LEEDB_PG_URL=postgresql://…` it uses that database instead. It covers values of every kind (64-bit
limits, subnormal reals, Chinese and emoji, binary `bytea`, NULL), `numeric`, error messages, and the same builder and
mapping run as `tests/Orm.lee`, whose results it matches.

The same files also build natively (`lee build -o build/Basic tests/Basic.lee && ./build/Basic`) and print the same.

## Requests to Lee

[doc/lee-requests.md](doc/lee-requests.md) lists what leedb asked of Lee. The first four were resolved in Lee 2.13.0
(byte arrays over `@[extern_c]`, link flags in `[ffi] run`, `«…»` names, optional `[ffi]`), and leedb uses them.
Open: `|>.where` with a keyword method name (#5), and `lee run FILE -- ARGS` passing `--` to `main` (#6).

## License

MIT
