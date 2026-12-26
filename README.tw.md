# leedb：Lee 的 SQLite 資料庫與全文檢索

[English](README.md) | [繁體中文](README.tw.md)

給 [Lee](https://github.com/ccc-lee/lee) 程式用的資料庫，全部透過 Lee 的 `@[extern_c]` FFI（Lee 本身不需修改）：

- **`Sqlite`**（`src/Sqlite.lee`）：SQLite 資料庫。一層很薄的 C shim（`native/leedb.c`）包裝系統的 `libsqlite3`；API 提供值、
  `?` 參數、查詢、交易，以及帶有 SQLite 原始訊息的錯誤。
- **`Search`**（`src/Search.lee`）：以 [tantivy](https://github.com/quickwit-oss/tantivy)（Rust，類似 Lucene）為核心的全文檢索
  引擎。一層 C ABI（`native/fts`）包裝它；API 提供 schema、文件、以 tantivy 查詢語言排序的搜尋、摘要（snippet）、刪除與
  commit，索引可放在磁碟或記憶體。中文、日文、韓文開箱即可搜尋（每個 CJK 字是一個詞，多字的查詢視為片語）。

## 快速開始

需要 `lee`（2.3 以上）、C 編譯器與 Rust（`cargo`）：

```bash
sh native/build.sh                # 一次即可：建置 tantivy 層（會從 crates.io 下載 tantivy，約 2 分鐘）
lee test                          # 在 VM 上跑測試
lee run examples/Books.lee        # SQLite 範例
lee run examples/DocSearch.lee    # 全文檢索範例：搜尋本 repository 的 Markdown 文件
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

然後 `import leedb`（即模組 `Sqlite`）及／或 `import leedb.Search`。leedb 的 `lee.toml` 中 `[ffi]` 區段會一起帶入，專案裡
的 `lee build`、`lee run`、`lee test` 都會自動找到原生程式碼。請先在 leedb 裡跑一次 `sh native/build.sh`：`[ffi]` 對整個套件
生效，所以只用 `Sqlite` 的程式也需要 tantivy 函式庫存在（[需求 4](doc/lee-requests.md)）。`lee build` 產生的執行檔是獨立的
（tantivy 靜態連結，而且只會連進有用到 `Search` 的程式）。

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

## 運作方式

`@[extern_c]` 函式只接受 `UInt64`、`Ptr`、`String` 與 `Bool`，所以 shim 只用這幾種：連線與預備敘述是 `Ptr`，整數與實數以
64 位元字組傳遞，文字以字串，BLOB 以十六進位文字（`@[extern_c]` 還不支援位元組陣列）。每個可能失敗的 C 呼叫都會記錄結果，
`leedb_error()` 回傳 `""` 或 SQLite 的訊息，Lee 端再轉成 `Except IO.Error`。

`lee.toml` 告訴 Lee 如何找到 shim：

```toml
[ffi]
build = ["native/leedb.c", "-lsqlite3"]   # lee build：編進程式並連結 libsqlite3
run = ["native/leedb_run.c"]              # lee run／lee test：編成共享函式庫後載入
```

`lee run` 編譯 `.c` 檔時不加連結參數，所以 `native/leedb_run.c` 以 `LEEDB_DLOPEN` 編譯同一份 shim，用 `dlopen` 載入
`libsqlite3`（macOS 為 `/usr/lib/libsqlite3.dylib`，Linux 為 `libsqlite3.so.0`；需要時以環境變數 `LEEDB_SQLITE` 指定路徑）。

檢索層（`native/fts/src/lib.rs`）是一個 Rust crate，同時編成靜態與共享函式庫，遵循同樣的規則：索引、schema builder、文件與
結果清單都是 `Ptr`；數字以 64 位元字組傳遞；`leefts_error()` 回傳 `""` 或 tantivy 的訊息。搜尋回傳一份結果清單，Lee 逐欄
讀取，所以值取回時完全相同。`sh native/build.sh` 把函式庫複製到 `native/lib/`（`libleefts.a` 給 `lee build`；`libleefts.so`
給 `lee run`：在 macOS 上是以這個名字存放的 `.dylib`，`dlopen` 照樣接受）。

```toml
[ffi]
build = ["native/leedb.c", "-lsqlite3", "native/lib/libleefts.a", "-ldl", "-lm"]
run = ["native/leedb_run.c", "native/lib/libleefts.so"]
```

## 測試

```bash
lee test
```

- `tests/Basic.lee`：每種值經 `?` 參數寫入再讀回（NULL、零、負數、64 位元的上下限、`0.1`、極大與次正規實數、空字串、
  引號、中文與 emoji、空的與二進位 BLOB），確認完全相同；編號參數。
- `tests/Errors.lee`：錯誤 SQL、不存在的表、限制條件、參數個數不符、多個敘述、無法開啟的檔案的訊息；以 `exec`
  （`BEGIN`／`COMMIT`／`ROLLBACK`）及 `db.transaction` 做交易；`UPDATE` 與 `DELETE` 回報的更動列數。

- `tests/FullText.lee`：中英文文件；大小寫、任一詞／每個詞、CJK 片語、欄位、完整字串、整數範圍（含負數）、排除、片語、
  計數、offset、多值欄位、排序、摘要、刪除、commit 與 rollback、錯誤訊息、磁碟上的索引關閉後重新開啟。

同樣的檔案也能編成原生程式（`lee build -o build/Basic tests/Basic.lee && ./build/Basic`），輸出相同。

## 對 Lee 的需求

能讓 leedb 更簡單的 Lee 改進列在 [doc/lee-requests.md](doc/lee-requests.md)：`@[extern_c]` 支援位元組陣列（給 BLOB 用），
`[ffi] run` 的 `.c` 檔能加連結參數（就能拿掉 dlopen 版本），以及 `[ffi]` 能分模組或設為選用（只用 `Sqlite` 就不需要 Rust）。

## 授權

MIT
