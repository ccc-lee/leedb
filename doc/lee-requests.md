# 對 Lee 的需求

leedb 開發中遇到、需要 Lee（語言、編譯器、執行時期、工具鏈）提供或修正的事項。leedb 不修改 Lee 的 repository，先以
workaround 處理，Lee 改好後再移除。

| # | 需求 | 目前的 workaround | 狀態 |
|---|---|---|---|
| 1 | `@[extern_c]` 的參數與結果能是 `Array UInt8`（C 端看到 `const uint8_t *` 加長度，例如拆成兩個參數 `ptr, len`；結果同理由 C 回傳長度與緩衝區，Lee 複製）。SQLite 的 BLOB、雜湊、壓縮等 C 函式庫都以位元組陣列交換資料 | BLOB 以小寫十六進位字串跨越 FFI（Lee 端 `Std.Hex.encode`／`decode`，C 端 `leedb_bind_blob_hex`、`leedb_column_blob_hex`），資料量變兩倍、多一次轉換 | 待 Lee |
| 2 | `lee.toml` 的 `[ffi] run` 列出的 `.c` 檔，`lee run`／`lee test` 以 `cc -shared -fPIC -O2` 編譯，**不能加連結參數**。在 macOS 上，呼叫外部函式庫（例如 `sqlite3_open_v2`）的 `.c` 檔因此連結失敗（undefined symbols）。希望 `run` 裡以 `-` 開頭的項目（`-lsqlite3`、`-L…`、`-framework X`）傳給編譯 `.c` 的 `cc`，或另設 `run_flags = ["-lsqlite3"]` | `native/leedb_run.c` 定義 `LEEDB_DLOPEN` 後 `#include "leedb.c"`：同一份 shim 改用 `dlopen`／`dlsym` 取得 SQLite 的函式（`[ffi] run = ["native/leedb_run.c"]`）；`lee build` 仍直接連結 `-lsqlite3` | 待 Lee |
| 3 | （低優先）支援 Lean 的 `«…»` 名稱，讓關鍵字也能當名稱：`def «open» …` 目前報 `expected a name, found 'open'`。leedb 的 API 需要 `Sqlite.open` | 在 namespace 外面寫全名 `def Sqlite.open (path : String) …`（可行） | 待 Lee（低優先） |
| 4 | 套件的 `[ffi]` 能分模組或設為選用。leedb 有兩個模組：`Sqlite`（C shim，只需系統的 libsqlite3）與 `Search`（tantivy，需先以 cargo 建置 Rust 靜態函式庫）。`[ffi]` 對整個套件生效，所以只用 `Sqlite` 的程式也要先 `sh native/build.sh`：`lee run` 會因 `cannot load 'native/lib/libleefts.so'` 失敗，`lee build` 會因找不到 `native/lib/libleefts.a` 失敗。希望例如 `[ffi.Search]`（只有 import 了 `Search` 的程式才帶入）、或 `optional = true`（檔案不存在就略過，等到真的呼叫該 C 函式才報錯） | README 註明使用 leedb 前先跑一次 `sh native/build.sh`（需要 cargo）；或把 tantivy 拆成另一個套件 | 待 Lee |

## 最小重現

### 1. `Array UInt8` 參數

```lean
@[extern_c "sum_bytes"] def sumBytes (b : Array UInt8) : UInt64 := 0
```

`lee check` 拒絕這個型別（只接受 `UInt8`…`UInt64`、`Bool`、`Ptr`、`String`）。

### 2. `[ffi] run` 的 `.c` 不能連結外部函式庫

`lee.toml`：

```toml
[package]
name = "repro"
version = "0.1.0"
main = "src/Main.lee"

[ffi]
build = ["native/v.c", "-lsqlite3"]
run = ["native/v.c"]
```

`native/v.c`：

```c
#include <sqlite3.h>
const char *v_version(void) { return sqlite3_libversion(); }
```

`src/Main.lee`：

```lean
@[extern_c "v_version"] opaque version : IO String
def main : IO Unit := do IO.println (← version)
```

`lee build && ./build/repro` 印出版本；`lee run` 在 macOS 上報 `cannot compile 'native/v.c' with cc`（`ld: symbol(s) not found for architecture arm64`）。

### 3. `«open»`

```lean
namespace Sqlite
def «open» (path : String) : Nat := path.length
end Sqlite
```

`lee check`：`expected a name, found 'open'`。

### 4. `[ffi]` 對整個套件生效

在 leedb（未跑過 `sh native/build.sh`）執行只用 SQLite 的範例：

```sh
lee run examples/Books.lee     # ffi: cannot load `native/lib/libleefts.so`: … (no such file)
lee build examples/Books.lee   # clang: error: no such file or directory: 'native/lib/libleefts.a'
```

`examples/Books.lee` 只 `import Sqlite`，沒有用到 `Search` 的任何 C 函式。
