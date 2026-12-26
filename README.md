# leedb: SQLite and full-text search for Lee

[English](README.md) | [繁體中文](README.tw.md)

Databases for [Lee](https://github.com/ccc-lee/lee) programs, through Lee's `@[extern_c]` FFI (Lee itself is unchanged):

- **`Sqlite`** (`src/Sqlite.lee`): SQLite databases. A thin C shim (`native/leedb.c`) wraps the system's `libsqlite3`;
  the API gives values, `?` parameters, queries, transactions and errors that carry SQLite's own message.
- **`Search`** (`src/Search.lee`): a full-text search engine on [tantivy](https://github.com/quickwit-oss/tantivy)
  (Rust, Lucene-like). A C-ABI layer (`native/fts`) wraps it; the API gives schemas, documents, ranked queries in
  tantivy's query language, snippets, deletes and commits, on disk or in memory. Chinese, Japanese and Korean text is
  searchable out of the box (each CJK character is a term, a multi-character query is a phrase).

## Quick start

With `lee` (2.3 or later), a C compiler and Rust (`cargo`):

```bash
sh native/build.sh                # once: the tantivy layer (downloads tantivy from crates.io, ~2 min)
lee test                          # the tests, on the VM
lee run examples/Books.lee        # the SQLite example on the VM
lee run examples/DocSearch.lee    # the search example: this repository's Markdown, searched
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

then `import leedb` (the module `Sqlite`) and/or `import leedb.Search`. The `[ffi]` section of leedb's `lee.toml` comes
along, so `lee build`, `lee run` and `lee test` in your project find the native code by themselves. Run
`sh native/build.sh` in leedb once first: `[ffi]` applies to the whole package, so even a program that uses only
`Sqlite` needs the tantivy library to exist ([request 4](doc/lee-requests.md)). The executables `lee build` makes are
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

The search layer (`native/fts/src/lib.rs`) is a Rust crate built as both a static library and a shared one. It
follows the same rules: indexes, schema builders, documents and hit lists are `Ptr`s; numbers cross as 64-bit words;
`leefts_error()` gives `""` or tantivy's message. A search returns a hit list that Lee reads field by field, so
values come back exactly. `sh native/build.sh` copies the libraries to `native/lib/` (`libleefts.a` for
`lee build`; `libleefts.so` for `lee run`: a `.dylib` on macOS under that name, which `dlopen` accepts).

```toml
[ffi]
build = ["native/leedb.c", "-lsqlite3", "native/lib/libleefts.a", "-ldl", "-lm"]
run = ["native/leedb_run.c", "native/lib/libleefts.so"]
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

- `tests/FullText.lee`: English and Chinese documents; case, any/every word, CJK phrases, fields, exact strings,
  integer ranges (negative too), negation, phrases, counts, offsets, multi-valued fields, ranking, snippets, deletes,
  commit and rollback, error messages, an index on disk closed and reopened.

The same files also build natively (`lee build -o build/Basic tests/Basic.lee && ./build/Basic`) and print the same.

## Requests to Lee

What would make leedb simpler is in [doc/lee-requests.md](doc/lee-requests.md): byte arrays over `@[extern_c]` (for
blobs), link flags for `.c` files in `[ffi] run` (to drop the dlopen variant), and `[ffi]` entries per module or
optional (so `Sqlite` users need no Rust).

## License

MIT
