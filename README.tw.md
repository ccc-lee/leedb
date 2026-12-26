# leedb：Lee 的資料庫：SQLite、PostgreSQL、查詢建構器與全文檢索

[English](README.md) | [繁體中文](README.tw.md)

給 [Lee](https://github.com/ccc-lee/lee) 程式用的資料庫，全部透過 Lee 的 `@[extern_c]` FFI（Lee 本身不需修改）：

- **`Sqlite`**（`src/Sqlite.lee`）：SQLite 資料庫。一層很薄的 C shim（`native/leedb.c`）包裝系統的 `libsqlite3`；API 提供值、
  `?` 參數、查詢、交易，以及帶有 SQLite 原始訊息的錯誤。
- **`Search`**（`src/Search.lee`）：以 [tantivy](https://github.com/quickwit-oss/tantivy)（Rust，類似 Lucene）為核心的全文檢索
  引擎。一層 C ABI（`native/fts`）包裝它；API 提供 schema、文件、以 tantivy 查詢語言排序的搜尋、摘要（snippet）、刪除與
  commit，索引可放在磁碟或記憶體。中文、日文、韓文開箱即可搜尋（每個 CJK 字是一個詞，多字的查詢視為片語）。
- **`Sql`**（`src/Sql.lee`）：鏈式 API 的查詢建構器（`Sql.from "users" |>.filter … |>.join … |>.orderBy …`），加上輕量的
  物件關聯對映（為自己的 structure 寫 `FromRow`／`ToRow` instance，資料列與 structure 互轉）。查詢依連線的方言（SQLite、
  PostgreSQL、MySQL）產生 SQL，透過與後端無關的 `Sql.Conn` 執行。
- **`Postgres`**（`src/Postgres.lee`）：透過 libpq（`native/leepg.c`）連 PostgreSQL，可直接下 SQL，也可當成 `Sql.Conn`。
- **`Database`**（`src/Database.lee`）：`Database.connect "sqlite:app.db"` 或 `"postgres://…"`：依 URL 選擇後端，同一個
  程式在兩種資料庫上都能跑。

## 快速開始

有 `lee`（2.13 以上）與 C 編譯器，SQLite 就能直接使用：

```bash
lee run examples/Books.lee        # SQLite 範例（VM）
```

全文檢索另外需要 Rust（`cargo`），建置一次即可：

```bash
sh native/build.sh                # 建置 tantivy 層（會從 crates.io 下載 tantivy，約 2 分鐘）
lee run examples/DocSearch.lee    # 全文檢索範例：搜尋本 repository 的 Markdown 文件
lee test                          # 在 VM 上跑所有測試
```

或編成原生程式：

```bash
lee build -o build/Books examples/Books.lee && ./build/Books
```

SQLite 本身：macOS 的 Command Line Tools SDK 已附 `sqlite3.h` 與 `libsqlite3`，不必另外安裝。Linux 需安裝開發套件
（Debian/Ubuntu：`sudo apt install libsqlite3-dev`；Fedora：`sudo dnf install sqlite-devel`）。

在自己的專案使用 leedb：

```bash
lee add leedb --path ../leedb     # 或 --git https://github.com/ccc-lee/leedb
```

然後 `import leedb`（即模組 `Sqlite`）、`import leedb.Sql`、`import leedb.Database`、`import leedb.Postgres` 或
`import leedb.Search`。leedb 的 `lee.toml` 中 `[ffi]` 區段會一起帶入，專案裡
的 `lee build`、`lee run`、`lee test` 都會自動找到原生程式碼。要用 `Search`，先在 leedb 裡跑一次 `sh native/build.sh`；在那之前
tantivy 函式庫會被略過（leedb 的 `[ffi]` 設了 `optional = true`），`Sqlite` 照常可用，呼叫 `Search` 則會回報缺少該函式。
`lee build` 產生的執行檔是獨立的（tantivy 靜態連結，而且只會連進有用到 `Search` 的程式）。

## 範例

```lean
import Sqlite

def main : IO Unit := do
  let db ← IO.ofExcept (← Sqlite.open ":memory:")      -- 或檔案路徑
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

`examples/Books.lee` 是較完整的例子：兩張表、在交易中插入、join 與彙總查詢、Unicode 文字。

## SQLite API（`namespace Sqlite`）

| | |
|---|---|
| `inductive Value` | `null`、`int (i : Int)`、`real (x : Float)`、`text (s : String)`、`blob (b : Array UInt8)`；`deriving BEq, Repr, Inhabited`；`ToString`；`int?`、`real?`、`text?`、`blob?`、`isNull` |
| `structure Result` | `columns : Array String`、`rows : Array (Array Value)` |
| `Sqlite.open path : IO (Except IO.Error Db)` | 開啟或建立資料庫；`":memory:"` 是新的記憶體資料庫；也接受 `file:` URI |
| `db.exec sql : IO (Except IO.Error Unit)` | 執行腳本：以 `;` 分隔的多個敘述，不帶參數 |
| `db.run sql ps : IO (Except IO.Error Nat)` | 執行一個帶 `?` 參數的敘述；回傳更動的列數 |
| `db.query sql ps : IO (Except IO.Error Result)` | 執行一個帶 `?` 參數的查詢；回傳欄位名稱與各列 |
| `db.transaction body` | 先 `BEGIN`，`body` 回傳 `.ok` 就 `COMMIT`，否則 `ROLLBACK` |
| `db.lastInsertRowid : IO Int` | 這個連線最後一次插入的 rowid |
| `db.close : IO Unit` | 關閉連線 |
| `Sqlite.version : IO String` | SQLite 函式庫的版本 |

- **參數**寫成 `?`、`?1`、`?2`…，以 `List Value` 依序給值，值永遠不需要跳脫引號。給的個數與敘述需要的不同就是錯誤。
- **錯誤**是 `IO.Error`，其文字（`toString e`）就是 SQLite 的訊息，例如 `near "CREAT": syntax error`、
  `UNIQUE constraint failed: t.name`。敘述失敗後連線仍可繼續使用。
- `run` 與 `query` 只接受一個敘述（結尾的 `;` 與空白沒關係）；腳本請用 `exec`。
- **整數**兩邊都是 64 位元二補數（`-9223372036854775808` … `9223372036854775807`），超出範圍會繞回。**實數**以 double 的
  64 個位元傳遞，取回時完全相同。
- **文字**是 UTF-8，可含 NUL 以外的任何字元（以 C 字串傳遞）。
- **BLOB** 取回為 `Array UInt8`。

## 全文檢索（`namespace Search`）

```lean
import Search

def main : IO Unit := do
  let idx ← IO.ofExcept (← Search.create "" [.string "id", .text "title", .text "body", .int "year"])  -- "" : 記憶體
  IO.ofExcept (← idx.add [("id", .text "1"), ("title", .text "Lee 語言"),
                          ("body", .text "依值型別的程式語言，證明與程式並存。"), ("year", .int 2026)])
  IO.ofExcept (← idx.add [("id", .text "2"), ("title", .text "tantivy"),
                          ("body", .text "A full-text search engine library in Rust."), ("year", .int 2016)])
  IO.ofExcept (← idx.commit)                                           -- commit 之後才搜得到
  let hits ← IO.ofExcept (← idx.searchSnippets "證明 OR search" 10 "body")
  for h in hits do
    IO.println s!"{h.text? "id"} {Search.plainSnippet h.snippet "[" "]"}"
  -- (some 1) 依值型別的程式語言，[證明]與程式並存
  -- (some 2) A full-text [search] engine library in Rust
  idx.close
```

| | |
|---|---|
| `structure Field` | `Field.text name`（斷詞；`cjk` tokenizer）、`Field.textWith name tokenizer`（`cjk`、`default`、`en_stem`、`whitespace`、`raw`）、`Field.string name`（整個值是一個詞：id、標籤）、`Field.int name`、`Field.real name`；都會儲存且可搜尋；`f.storedOnly` |
| `inductive Value` | `text (s : String)`、`int (i : Int)`、`real (x : Float)`；`Doc` 是 `List (String × Value)`（同一欄位可出現多次） |
| `Search.create dir fields` | 在目錄 `dir` 建立新索引（目錄不存在會建立），`dir` 為 `""` 時放在記憶體 |
| `Search.openDir dir`、`Search.openOrCreate dir fields` | 開啟既有索引（使用它儲存的 schema），或有就開、沒有就建 |
| `idx.add doc`、`idx.addAll docs` | 加入文件 |
| `idx.delete field value`、`idx.deleteAll` | 刪除含該詞的文件（`string` 欄位的完整值、一個詞、一個整數） |
| `idx.commit`、`idx.rollback` | 讓變更持久化並可搜尋，或捨棄變更 |
| `idx.search q n`、`idx.searchAll q n` | 最好的 `n` 筆結果（任一詞符合／每個詞都要符合） |
| `idx.searchSnippets q n field` | 同上，每筆附上 `field` 的 HTML 摘要（符合處以 `<b>` 標示）；`Search.plainSnippet` 轉成純文字 |
| `idx.run query` | 完整控制：`{ Search.Query.of q n with fields := ["title"], offset := 20, all := true, snippet := "body" }` |
| `idx.count q`、`idx.numDocs`、`idx.fields`、`idx.close` | 計數、schema、關閉（未 commit 的變更會捨棄） |
| `structure Hit` | `score : Float`（越高越好）、`doc : Doc`（儲存的欄位）、`snippet`；`h.get? f`、`h.text? f`、`h.int? f`、`h.getAll f` |

查詢使用 [tantivy 的查詢語言](https://docs.rs/tantivy/latest/tantivy/query/struct.QueryParser.html)：`詞 另一詞`（任一）、
`+必須 -排除`、`a AND b`、`a OR b`、`NOT a`、`"完整片語"`、`title:詞`、`year:[2000 TO 2010]`、`year:-5`、`詞^2`（加權）。沒指定
欄位時，在所有可搜尋的文字欄位中查找。結果以 BM25 排序。變更在 `commit` 後才看得到。錯誤是帶有 tantivy 訊息的 `IO.Error`
（`Syntax Error: title:(unclosed`、`Field does not exist: 'nofield'`）。

文字欄位預設的 `cjk` tokenizer 把文字切成由字母與數字組成的詞（轉小寫），並把每個漢字、假名或諺文字元各自當成一個詞，
所以不需要詞典，`檢索` 就能在 `全文檢索引擎` 中找到片語「檢索」，摘要也會把 `<b>檢索</b>` 標成一整段。

## 查詢建構器與 ORM（`namespace Sql`、`Database`）

為什麼選查詢建構器加輕量對映，而不是完整的 ORM：Lee 沒有反射，也不能為自訂 class 做 `deriving`，ORM 無法自動把 structure
對映到資料表；建構器則保留 SQL 的思維、值永遠以參數傳遞（不會有 SQL injection）、能像一般函式一樣組合。在它之上，兩個小
class 補上 ORM 的部分：每個 structure 寫一次 `FromRow` 與 `ToRow`，就能直接查詢、插入 structure。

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
  let c ← IO.ofExcept (← Database.connect (args.headD "sqlite::memory:"))   -- 或 "postgres://me@localhost/app"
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
| `Sql.from t`、`Sql.fromAs t a` | SELECT，再以 `.select [欄位]`、`.distinct`、`.filter 條件`（多個以 AND 連接）、`.join t on`、`.leftJoin t on`、`.joinAs`／`.leftJoinAs t a on`、`.crossJoin t`、`.groupBy [..]`、`.having 條件`、`.orderBy e`、`.orderByDesc e`、`.limit n`、`.offset n`、`.page k size` 細化 |
| 運算式 | `col "t.c"`、`int`、`real`、`str`、`blob`、`bool`、`null`、`val v`、數字；`=.` `<>.` `<.` `<=.` `>.` `>=.` `~.`（LIKE）`&&.` `\|\|.` `+.` `-.` `*.` `/.` `++.`（字串串接）；`isNull`、`isNotNull`、`isIn e [..]`、`notIn`、`between`、`not`、`allOf`、`anyOf`；`count`、`countAll`、`sum`、`avg`、`min`、`max`、`lower`、`upper`、`length`、`coalesce`、`fn 名稱 參數`；`e.as "名稱"`；其他用 `raw "含 ? 的 SQL" [值]` |
| `insertInto t [(c, e)]`、`insertRows t cols rows` | INSERT；`.orIgnore`、`.upsert [鍵]`（`ON CONFLICT … DO UPDATE`／MySQL `ON DUPLICATE KEY`）、`.returning [欄位]` |
| `Sql.update t [(c, e)]`、`Sql.deleteFrom t` | UPDATE（`.set c e`）與 DELETE，加 `.filter 條件`（沒加就是全部資料列） |
| `Column.id`、`.integer`、`.text`、`.real`、`.blob`、`.bool`、`.any` | `c.createTable` 的欄位，可加 `.primaryKey`、`.notNull`、`.unique`、`.default v`、`.references t c`、`.referencesCascade t c`、`.check sql`；型別與自動編號主鍵依方言產生 |
| `Sql.Conn` | `c.fetch q`（欄位與資料列）、`c.fetchRows`、`c.fetchOne`、`c.fetchValue`、`c.fetchAs T q`、`c.execute q`（更動列數）、`c.fetchInsert`、`c.insert t x`、`c.insertRow t key x`（新的鍵值）、`c.updateRow t x cond`、`c.createTable`、`c.dropTable`、`c.transaction body`、`c.exec script`、`c.close`、`c.dialect` |
| `Row` | `r.get? c`、`r.int? c`、`r.real? c`、`r.text? c`；給 `FromRow` 用：`r.int c`、`r.nat c`、`r.real c`、`r.text c`、`r.bool c`、`r.opt c Row.text`（NULL 為 `none`）；錯誤訊息會說明欄位不存在或型別不符 |
| `toSql dialect q` | SQL 文字與參數，可檢視或自行執行 |
| `Database.connect url` | `sqlite::memory:`、`sqlite:app.db`、`sqlite:///abs/path.db`、`postgres://…`／`postgresql://…` |

同一個查詢在三種方言（`tests/SqlRender.lee` 有更多例子）：

```text
SELECT "name" FROM "users" WHERE ("age" >= ?) LIMIT ? OFFSET ?        -- SQLite
SELECT "name" FROM "users" WHERE ("age" >= $1) LIMIT $2 OFFSET $3     -- PostgreSQL
SELECT `name` FROM `users` WHERE (`age` >= ?) LIMIT ? OFFSET ?        -- MySQL
```

後端：SQLite 內建。PostgreSQL 只在執行時需要 libpq（macOS `brew install libpq`、Debian/Ubuntu `apt install libpq5`，或
`LEEDB_LIBPQ=/path/to/libpq`）：沒有它 leedb 照樣能編譯、連結，連線時才會回報缺少。PostgreSQL 的值：bool 與整數取回為
`.int`，`real`／`double` 為 `.real`；`numeric` 若是 64 位元放得下的整數則為 `.int`（所以 `sum`、`count` 在兩種後端都是整數），
否則為 `.real`；`bytea` 為 `.blob`，其餘為 `.text`。PostgreSQL 的錯誤訊息和 SQLite 一樣是一行：訊息本身，括號內附上細節
（`duplicate key value violates unique constraint "users_name_key" (Key (name)=(Ann) already exists.)`）。MySQL 目前只有方言（能產生 SQL，還沒有
MySQL 連線）。`Database.connect` 開的 SQLite 連線會強制外鍵；所有 SQLite 連線都把 `"x"` 嚴格當成識別字，拼錯的欄位會報錯
（`no such column: "nope"`），而不是變成字串。另外 Lee 的 `|>.where` 無法解析（關鍵字），所以方法叫 `filter`；`(q).where c`
也可以。

`examples/Shop.lee` 在給定的任何 URL 上跑同一家商店（資料表、structure、交易、join、彙總、`HAVING`）：
`lee run examples/Shop.lee`、`lee run examples/Shop.lee sqlite:build/shop.db`、
`lee run examples/Shop.lee postgresql://me@localhost/shop`。

## 運作方式

`@[extern_c]` 函式接受 `UInt64`、`Ptr`、`String`、`Bool` 與 `Array UInt8`，所以 shim 只用這幾種：連線與預備敘述是 `Ptr`，
整數與實數以 64 位元字組傳遞，文字以字串，BLOB 以位元組陣列（傳入 C 時是指標加長度；傳回時是 `malloc` 的緩衝區，由 Lee
複製後釋放）。每個可能失敗的 C 呼叫都會記錄結果，`leedb_error()` 回傳 `""` 或 SQLite 的訊息，Lee 端再轉成 `Except IO.Error`。

檢索層（`native/fts/src/lib.rs`）是一個 Rust crate，同時編成靜態與共享函式庫，遵循同樣的規則：索引、schema builder、文件與
結果清單都是 `Ptr`；數字以 64 位元字組傳遞；`leefts_error()` 回傳 `""` 或 tantivy 的訊息。搜尋回傳一份結果清單，Lee 逐欄
讀取，所以值取回時完全相同。`sh native/build.sh` 把函式庫複製到 `native/lib/`（`libleefts.a` 給 `lee build`；`libleefts.so`
給 `lee run`：在 macOS 上是以這個名字存放的 `.dylib`，`dlopen` 照樣接受）。

PostgreSQL shim（`native/leepg.c`）自行宣告用到的幾個 libpq 函式，第一次連線時以 `dlopen` 載入 libpq；參數以文字傳給
伺服器（BLOB 用二進位），結果依欄位型別轉換。

`lee.toml` 告訴 Lee 這些檔案在哪裡：

```toml
[ffi]
build = ["native/leedb.c", "native/leepg.c", "-lsqlite3", "native/lib/libleefts.a", "-ldl", "-lm"]   # lee build
run = ["native/leedb.c", "native/leepg.c", "-lsqlite3", "-ldl", "native/lib/libleefts.so"]           # lee run／test
optional = true                                                                     # 尚未建置的檔案略過
```

## 測試

```bash
lee test
```

- `tests/Basic.lee`：每種值經 `?` 參數寫入再讀回（NULL、零、負數、64 位元的上下限、`0.1`、極大與次正規實數、空字串、
  引號、中文與 emoji、空的與二進位 BLOB），確認完全相同；編號參數。
- `tests/Errors.lee`：錯誤 SQL、不存在的表、限制條件、參數個數不符、多個敘述、無法開啟的檔案的訊息；以 `exec`
  （`BEGIN`／`COMMIT`／`ROLLBACK`）及 `db.transaction` 做交易；`UPDATE` 與 `DELETE` 回報的更動列數。

- `tests/SqlRender.lee`：建構器在 SQLite、PostgreSQL、MySQL 產生的 SQL：識別字引號、參數佔位符、join、分組、limit 與
  offset、字串串接、空的 `IN`、raw SQL、特殊識別字、insert-or-ignore、帶 `RETURNING` 的 upsert、多列插入、更新、刪除、
  含各種欄位型別與限制條件的 `CREATE TABLE`、索引。
- `tests/Orm.lee`：在 SQLite 上經 `Database.connect` 端到端測試建構器與對映：structure 寫入再讀回（含 `Option` 與 `Bool`
  欄位）、含彙總與 `HAVING` 的 join、`LIKE` 與 `IN`、`fetchOne`、`fetchValue`、分頁、更新、upsert、insert-or-ignore、
  失敗而 rollback 的交易、`ON DELETE CASCADE`、外鍵與未知欄位錯誤、對映錯誤、未知的 URL。
- `tests/FullText.lee`：中英文文件；大小寫、任一詞／每個詞、CJK 片語、欄位、完整字串、整數範圍（含負數）、排除、片語、
  計數、offset、多值欄位、排序、摘要、刪除、commit 與 rollback、錯誤訊息、磁碟上的索引關閉後重新開啟。

`pgtest/Pg.lee` 對真正的伺服器測試 PostgreSQL 後端；它需要伺服器，所以 `lee test` 不跑它。`sh pgtest/run.sh` 會在
`build/pgdata` 建一個用完即丟的資料庫叢集（埠號 54329；需要 `PATH` 上有 PostgreSQL 的 `initdb` 與 `pg_ctl`，或 Homebrew 的
`postgresql@18`），以 `lee run` 與 `lee build` 的執行檔各跑一次，再關掉伺服器；設了 `LEEDB_PG_URL=postgresql://…` 則改用那個
資料庫。內容涵蓋各種值（64 位元上下限、次正規實數、中文與 emoji、二進位 `bytea`、NULL）、`numeric`、錯誤訊息，以及與
`tests/Orm.lee` 相同的建構器與對映流程，結果也與它一致。

同樣的檔案也能編成原生程式（`lee build -o build/Basic tests/Basic.lee && ./build/Basic`），輸出相同。

## 對 Lee 的需求

[doc/lee-requests.md](doc/lee-requests.md) 列出 leedb 向 Lee 提出的需求。前四項已在 Lee 2.13.0 解決（`@[extern_c]` 支援位元組
陣列、`[ffi] run` 可加連結參數、`«…»` 名稱、選用的 `[ffi]`），leedb 已改用。尚待處理：`|>.` 後接關鍵字名稱的方法（#5），
以及 `lee run FILE -- ARGS` 會把 `--` 傳給 `main`（#6）。

## 授權

MIT
