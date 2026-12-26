# leedb：Lee 的 SQLite 資料庫

[English](README.md) | [繁體中文](README.tw.md)

讓 [Lee](https://github.com/ccc-lee/lee) 程式使用 SQLite 資料庫。一層很薄的 C shim（`native/leedb.c`）透過 Lee 的
`@[extern_c]` FFI 包裝系統的 `libsqlite3`；模組 `Sqlite`（`src/Sqlite.lee`）在上面提供小而安全的 API：值、參數、查詢，
以及帶有 SQLite 原始訊息的錯誤。Lee 本身不需修改。

## 快速開始

需要 `lee`（2.3 以上）與 C 編譯器：

```bash
lee test                          # 在 VM 上跑測試
lee run examples/Books.lee        # 在 VM 上跑範例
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

然後 `import leedb`（即模組 `Sqlite`）。leedb 的 `lee.toml` 中 `[ffi]` 區段會一起帶入，專案裡的 `lee build`、`lee run`、
`lee test` 都會自動找到 shim。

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

## API（`namespace Sqlite`）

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

## 測試

```bash
lee test
```

- `tests/Basic.lee`：每種值經 `?` 參數寫入再讀回（NULL、零、負數、64 位元的上下限、`0.1`、極大與次正規實數、空字串、
  引號、中文與 emoji、空的與二進位 BLOB），確認完全相同；編號參數。
- `tests/Errors.lee`：錯誤 SQL、不存在的表、限制條件、參數個數不符、多個敘述、無法開啟的檔案的訊息；以 `exec`
  （`BEGIN`／`COMMIT`／`ROLLBACK`）及 `db.transaction` 做交易；`UPDATE` 與 `DELETE` 回報的更動列數。

同樣的檔案也能編成原生程式（`lee build -o build/Basic tests/Basic.lee && ./build/Basic`），輸出相同。

## 對 Lee 的需求

能讓 leedb 更簡單的 Lee 改進列在 [doc/lee-requests.md](doc/lee-requests.md)：`@[extern_c]` 支援位元組陣列（給 BLOB 用），
以及 `[ffi] run` 的 `.c` 檔能加連結參數（就能拿掉 dlopen 版本）。

## 授權

MIT
