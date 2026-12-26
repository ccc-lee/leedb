//! leefts: a C ABI over tantivy for Lee's `@[extern_c]` (leedb's `Search` module).
//!
//! `@[extern_c]` passes `UInt64`, `Ptr` (as `uint64_t`), `String`
//! (`const char *`) and `Bool`, so this layer speaks only those:
//! - schema builders, indexes, documents and hit lists are pointers;
//! - integers cross as 64-bit two's complement, reals as the `f64`'s bits;
//! - text crosses as NUL-terminated UTF-8.
//!
//! Errors: every fallible call records its outcome; `leefts_error()` gives ""
//! after a success and tantivy's message after a failure. Strings handed back
//! live until the next call that returns a string (Lee copies them at once).
//!
//! Text fields use the tokenizer `cjk` by default: words of letters and
//! digits as tantivy's `default` (lowercased), and each Han, Kana or Hangul
//! character as a token of its own, so Chinese and Japanese text is
//! searchable without a dictionary (a query of several characters becomes a
//! phrase query).

use std::cell::RefCell;
use std::ffi::{c_char, CStr, CString};

use tantivy::collector::{Count, TopDocs};
use tantivy::query::QueryParser;
use tantivy::schema::{
    Field, FieldType, IndexRecordOption, NumericOptions, Schema, SchemaBuilder,
    TextFieldIndexing, TextOptions, Value,
};
use tantivy::snippet::SnippetGenerator;
use tantivy::tokenizer::{LowerCaser, TextAnalyzer, Token, TokenStream, Tokenizer};
use tantivy::{Index, IndexReader, IndexWriter, ReloadPolicy, TantivyDocument, Term};

// ------------------------------------------------------------------ errors

thread_local! {
    static ERROR: RefCell<CString> = RefCell::new(CString::default());
    static OUT: RefCell<CString> = RefCell::new(CString::default());
}

fn set_error(msg: impl ToString) {
    let s = msg.to_string().replace('\0', " ");
    ERROR.with(|e| *e.borrow_mut() = CString::new(s).unwrap_or_default());
}

fn clear_error() {
    ERROR.with(|e| *e.borrow_mut() = CString::default());
}

/// Records the outcome of `r`: its value, or `None` with the error set.
fn ok<T, E: ToString>(r: Result<T, E>) -> Option<T> {
    match r {
        Ok(v) => {
            clear_error();
            Some(v)
        }
        Err(e) => {
            set_error(e);
            None
        }
    }
}

/// A string for Lee, kept until the next one.
fn out(s: &str) -> *const c_char {
    let c = CString::new(s.replace('\0', " ")).unwrap_or_default();
    OUT.with(|o| {
        *o.borrow_mut() = c;
        o.borrow().as_ptr()
    })
}

fn arg<'a>(s: *const c_char) -> &'a str {
    if s.is_null() {
        return "";
    }
    // SAFETY: Lee passes a NUL-terminated UTF-8 string that outlives the call.
    unsafe { CStr::from_ptr(s) }.to_str().unwrap_or("")
}

/// "" after a success, else the message of the last failure.
#[no_mangle]
pub extern "C" fn leefts_error() -> *const c_char {
    ERROR.with(|e| e.borrow().as_ptr())
}

/// The version of tantivy.
#[no_mangle]
pub extern "C" fn leefts_version() -> *const c_char {
    out(&tantivy::version_string().to_string())
}

fn boxed<T>(v: T) -> u64 {
    Box::into_raw(Box::new(v)) as u64
}

/// # Safety
/// `p` came from `boxed::<T>` and is still alive.
unsafe fn get<'a, T>(p: u64) -> &'a mut T {
    &mut *(p as *mut T)
}

/// # Safety
/// `p` came from `boxed::<T>`; it is not used again.
unsafe fn take<T>(p: u64) -> T {
    *Box::from_raw(p as *mut T)
}

// --------------------------------------------------------------- tokenizer

fn is_cjk(c: char) -> bool {
    matches!(c as u32,
        0x3040..=0x30FF       // Hiragana, Katakana
        | 0x3400..=0x4DBF     // CJK Extension A
        | 0x4E00..=0x9FFF     // CJK Unified Ideographs
        | 0xAC00..=0xD7AF     // Hangul syllables
        | 0xF900..=0xFAFF     // CJK Compatibility Ideographs
        | 0x20000..=0x3134F)  // CJK Extensions B–G
}

#[derive(Clone, Default)]
struct CjkTokenizer {
    token: Token,
}

struct CjkStream<'a> {
    text: &'a str,
    pos: usize,
    token: &'a mut Token,
}

impl Tokenizer for CjkTokenizer {
    type TokenStream<'a> = CjkStream<'a>;
    fn token_stream<'a>(&'a mut self, text: &'a str) -> CjkStream<'a> {
        self.token.reset();
        CjkStream { text, pos: 0, token: &mut self.token }
    }
}

impl TokenStream for CjkStream<'_> {
    fn advance(&mut self) -> bool {
        self.token.text.clear();
        self.token.position = self.token.position.wrapping_add(1);
        let rest = &self.text[self.pos..];
        let mut it = rest.char_indices();
        while let Some((i, c)) = it.next() {
            let from = self.pos + i;
            if is_cjk(c) {
                let to = from + c.len_utf8();
                self.set(from, to);
                return true;
            }
            if c.is_alphanumeric() {
                let mut to = self.text.len();
                for (j, d) in it.by_ref() {
                    if !d.is_alphanumeric() || is_cjk(d) {
                        to = self.pos + j;
                        break;
                    }
                }
                self.set(from, to);
                return true;
            }
        }
        self.pos = self.text.len();
        false
    }
    fn token(&self) -> &Token {
        self.token
    }
    fn token_mut(&mut self) -> &mut Token {
        self.token
    }
}

impl CjkStream<'_> {
    fn set(&mut self, from: usize, to: usize) {
        self.token.offset_from = from;
        self.token.offset_to = to;
        self.token.text.push_str(&self.text[from..to]);
        self.pos = to;
    }
}

fn register_tokenizers(index: &Index) {
    index.tokenizers().register(
        "cjk",
        TextAnalyzer::builder(CjkTokenizer::default()).filter(LowerCaser).build(),
    );
}

// ------------------------------------------------------------------ schema

/// Field flags: 1 stored, 2 indexed, 4 fast.
const STORED: u64 = 1;
const INDEXED: u64 = 2;
const FAST: u64 = 4;

/// A schema being built (tantivy's builder panics on a duplicate name, so
/// names are checked here).
struct Sb {
    b: SchemaBuilder,
    names: Vec<String>,
}

fn new_field(sb: u64, name: *const c_char) -> Option<&'static mut SchemaBuilder> {
    // SAFETY: `sb` is a live schema builder.
    let sb = unsafe { get::<Sb>(sb) };
    let n = arg(name);
    if n.is_empty() || sb.names.iter().any(|m| m == n) {
        set_error(format!("field name `{n}` is empty or used twice"));
        return None;
    }
    sb.names.push(n.to_string());
    clear_error();
    Some(&mut sb.b)
}

#[no_mangle]
pub extern "C" fn leefts_schema_new() -> u64 {
    boxed(Sb { b: Schema::builder(), names: Vec::new() })
}

/// A text field cut into words by `tokenizer` (`cjk`, `default`, `raw`,
/// `en_stem`, `whitespace`); `raw` keeps the whole value as one term.
#[no_mangle]
pub extern "C" fn leefts_schema_text(sb: u64, name: *const c_char, tokenizer: *const c_char,
                                     flags: u64) -> bool {
    let Some(sb) = new_field(sb, name) else { return false };
    let mut opts = TextOptions::default();
    if flags & STORED != 0 {
        opts = opts.set_stored();
    }
    if flags & FAST != 0 {
        opts = opts.set_fast(None);
    }
    if flags & INDEXED != 0 {
        let tok = arg(tokenizer);
        let rec = if tok == "raw" { IndexRecordOption::Basic } else { IndexRecordOption::WithFreqsAndPositions };
        opts = opts.set_indexing_options(
            TextFieldIndexing::default().set_tokenizer(tok).set_index_option(rec));
    }
    sb.add_text_field(arg(name), opts);
    true
}

fn numeric(flags: u64) -> NumericOptions {
    let mut o = NumericOptions::default();
    if flags & STORED != 0 {
        o = o.set_stored();
    }
    if flags & INDEXED != 0 {
        o = o.set_indexed();
    }
    if flags & FAST != 0 {
        o = o.set_fast();
    }
    o
}

#[no_mangle]
pub extern "C" fn leefts_schema_i64(sb: u64, name: *const c_char, flags: u64) -> bool {
    let Some(sb) = new_field(sb, name) else { return false };
    sb.add_i64_field(arg(name), numeric(flags));
    true
}

#[no_mangle]
pub extern "C" fn leefts_schema_f64(sb: u64, name: *const c_char, flags: u64) -> bool {
    let Some(sb) = new_field(sb, name) else { return false };
    sb.add_f64_field(arg(name), numeric(flags));
    true
}

#[no_mangle]
pub extern "C" fn leefts_schema_free(sb: u64) {
    if sb != 0 {
        // SAFETY: `sb` is a schema builder not used again.
        drop(unsafe { take::<Sb>(sb) });
    }
}

// ------------------------------------------------------------------- index

struct Handle {
    index: Index,
    schema: Schema,
    reader: IndexReader,
    writer: Option<IndexWriter>,
}

fn handle(index: Index) -> Option<u64> {
    register_tokenizers(&index);
    let schema = index.schema();
    let reader = ok(index.reader_builder().reload_policy(ReloadPolicy::Manual).try_into())?;
    Some(boxed(Handle { index, schema, reader, writer: None }))
}

/// Builds the index for a schema builder (consumed): in memory when `dir`
/// is "", else in `dir` (created if missing); `mode` 0 creates a new index
/// (an error if one is there), 1 opens the one there or creates it.
#[no_mangle]
pub extern "C" fn leefts_create(sb: u64, dir: *const c_char, mode: u64) -> u64 {
    // SAFETY: `sb` is a schema builder not used again.
    let schema = unsafe { take::<Sb>(sb) }.b.build();
    let dir = arg(dir);
    let index = if dir.is_empty() {
        Some(Index::create_in_ram(schema))
    } else if let Some(()) = ok(std::fs::create_dir_all(dir)) {
        if mode == 0 {
            ok(Index::create_in_dir(dir, schema))
        } else {
            ok(tantivy::directory::MmapDirectory::open(dir).map_err(|e| e.to_string()))
                .and_then(|d| ok(Index::open_or_create(d, schema)))
        }
    } else {
        None
    };
    index.and_then(handle).unwrap_or(0)
}

/// Opens the index in `dir` with the schema it was made with.
#[no_mangle]
pub extern "C" fn leefts_open(dir: *const c_char) -> u64 {
    ok(Index::open_in_dir(arg(dir))).and_then(handle).unwrap_or(0)
}

/// Closes the index; changes not committed are dropped.
#[no_mangle]
pub extern "C" fn leefts_close(idx: u64) {
    if idx != 0 {
        // SAFETY: `idx` is an index handle not used again.
        let mut h = unsafe { take::<Handle>(idx) };
        if let Some(w) = h.writer.take() {
            let _ = w.wait_merging_threads();
        }
    }
}

fn writer(h: &mut Handle) -> Option<&mut IndexWriter> {
    if h.writer.is_none() {
        h.writer = Some(ok(h.index.writer_with_num_threads(1, 50_000_000))?);
    }
    h.writer.as_mut()
}

fn field(h: &Handle, name: &str) -> Option<Field> {
    ok(h.schema.get_field(name))
}

/// The number of fields, and each one's name and kind (1 text, 2 int, 3 real,
/// 0 other).
#[no_mangle]
pub extern "C" fn leefts_field_count(idx: u64) -> u64 {
    // SAFETY: `idx` is a live index handle.
    unsafe { get::<Handle>(idx) }.schema.fields().count() as u64
}

#[no_mangle]
pub extern "C" fn leefts_field_name(idx: u64, i: u64) -> *const c_char {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    out(h.schema.fields().nth(i as usize).map(|(_, e)| e.name()).unwrap_or(""))
}

fn kind(t: &FieldType) -> u64 {
    match t {
        FieldType::Str(_) => 1,
        FieldType::I64(_) => 2,
        FieldType::F64(_) => 3,
        _ => 0,
    }
}

#[no_mangle]
pub extern "C" fn leefts_field_kind(idx: u64, i: u64) -> u64 {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    h.schema.fields().nth(i as usize).map(|(_, e)| kind(e.field_type())).unwrap_or(0)
}

// --------------------------------------------------------------- documents

struct Doc {
    idx: u64,
    doc: TantivyDocument,
}

#[no_mangle]
pub extern "C" fn leefts_doc_new(idx: u64) -> u64 {
    boxed(Doc { idx, doc: TantivyDocument::new() })
}

fn with_field(d: u64, name: *const c_char, f: impl FnOnce(&mut TantivyDocument, Field, &FieldType)) -> bool {
    // SAFETY: `d` is a live document whose index is alive.
    let d = unsafe { get::<Doc>(d) };
    let h = unsafe { get::<Handle>(d.idx) };
    match field(h, arg(name)) {
        Some(fl) => {
            let t = h.schema.get_field_entry(fl).field_type().clone();
            f(&mut d.doc, fl, &t);
            true
        }
        None => false,
    }
}

fn wrong(name: *const c_char, want: &str) -> bool {
    set_error(format!("field `{}` does not hold {want}", arg(name)));
    false
}

#[no_mangle]
pub extern "C" fn leefts_doc_text(d: u64, name: *const c_char, s: *const c_char) -> bool {
    let mut good = true;
    let r = with_field(d, name, |doc, f, t| match t {
        FieldType::Str(_) => doc.add_text(f, arg(s)),
        _ => good = false,
    });
    r && (good || wrong(name, "text"))
}

#[no_mangle]
pub extern "C" fn leefts_doc_int(d: u64, name: *const c_char, v: u64) -> bool {
    let mut good = true;
    let r = with_field(d, name, |doc, f, t| match t {
        FieldType::I64(_) => doc.add_i64(f, v as i64),
        FieldType::F64(_) => doc.add_f64(f, v as i64 as f64),
        _ => good = false,
    });
    r && (good || wrong(name, "integers"))
}

#[no_mangle]
pub extern "C" fn leefts_doc_real(d: u64, name: *const c_char, bits: u64) -> bool {
    let mut good = true;
    let r = with_field(d, name, |doc, f, t| match t {
        FieldType::F64(_) => doc.add_f64(f, f64::from_bits(bits)),
        _ => good = false,
    });
    r && (good || wrong(name, "reals"))
}

#[no_mangle]
pub extern "C" fn leefts_doc_free(d: u64) {
    if d != 0 {
        // SAFETY: `d` is a document not used again.
        drop(unsafe { take::<Doc>(d) });
    }
}

/// Adds the document (consumed); visible to searches after a commit.
#[no_mangle]
pub extern "C" fn leefts_add(idx: u64, d: u64) -> bool {
    // SAFETY: `d` is a document not used again; `idx` a live handle.
    let d = unsafe { take::<Doc>(d) };
    let h = unsafe { get::<Handle>(idx) };
    match writer(h) {
        Some(w) => ok(w.add_document(d.doc)).is_some(),
        None => false,
    }
}

/// Deletes every document whose field `name` holds the term `s` (whole
/// value for `raw` fields) or the integer `v`.
#[no_mangle]
pub extern "C" fn leefts_delete_text(idx: u64, name: *const c_char, s: *const c_char) -> bool {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    let Some(f) = field(h, arg(name)) else { return false };
    let Some(w) = writer(h) else { return false };
    w.delete_term(Term::from_field_text(f, arg(s)));
    clear_error();
    true
}

#[no_mangle]
pub extern "C" fn leefts_delete_int(idx: u64, name: *const c_char, v: u64) -> bool {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    let Some(f) = field(h, arg(name)) else { return false };
    let Some(w) = writer(h) else { return false };
    w.delete_term(Term::from_field_i64(f, v as i64));
    clear_error();
    true
}

/// Deletes every document (after the next commit).
#[no_mangle]
pub extern "C" fn leefts_delete_all(idx: u64) -> bool {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    let Some(w) = writer(h) else { return false };
    ok(w.delete_all_documents()).is_some()
}

/// Makes the changes so far durable and visible to searches.
#[no_mangle]
pub extern "C" fn leefts_commit(idx: u64) -> bool {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    if let Some(w) = h.writer.as_mut() {
        if ok(w.commit()).is_none() {
            return false;
        }
    }
    ok(h.reader.reload()).is_some()
}

/// Drops the changes since the last commit.
#[no_mangle]
pub extern "C" fn leefts_rollback(idx: u64) -> bool {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    match h.writer.as_mut() {
        Some(w) => ok(w.rollback()).is_some(),
        None => {
            clear_error();
            true
        }
    }
}

#[no_mangle]
pub extern "C" fn leefts_num_docs(idx: u64) -> u64 {
    // SAFETY: `idx` is a live index handle.
    unsafe { get::<Handle>(idx) }.reader.searcher().num_docs()
}

// ------------------------------------------------------------------ search

enum Val {
    Text(String),
    Int(i64),
    Real(f64),
}

struct Hit {
    score: f32,
    snippet: String,
    fields: Vec<(String, Val)>,
}

fn parser(h: &Handle, fields: &str, and: bool) -> Option<QueryParser> {
    let defaults: Vec<Field> = if fields.is_empty() {
        h.schema.fields()
            .filter(|(_, e)| e.is_indexed() && matches!(e.field_type(), FieldType::Str(_)))
            .map(|(f, _)| f)
            .collect()
    } else {
        let mut v = Vec::new();
        for n in fields.split(',').map(str::trim).filter(|n| !n.is_empty()) {
            v.push(field(h, n)?);
        }
        v
    };
    let mut p = QueryParser::for_index(&h.index, defaults);
    if and {
        p.set_conjunction_by_default();
    }
    Some(p)
}

/// Runs `query` (tantivy's query language) over the fields named in
/// `fields` (comma-separated; "" = every indexed text field): the best
/// `limit` hits after skipping `offset`, each with its stored fields and,
/// when `snippet` names a field, an HTML snippet of it (`<b>` marks matches).
/// `flags` bit 1: every word must match (AND) instead of any (OR).
#[no_mangle]
pub extern "C" fn leefts_search(idx: u64, query: *const c_char, fields: *const c_char,
                                limit: u64, offset: u64, snippet: *const c_char,
                                flags: u64) -> u64 {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    let Some(p) = parser(h, arg(fields), flags & 1 != 0) else { return 0 };
    let Some(q) = ok(p.parse_query(arg(query))) else { return 0 };
    let searcher = h.reader.searcher();
    let collector = TopDocs::with_limit(limit.max(1) as usize).and_offset(offset as usize);
    let Some(top) = ok(searcher.search(&q, &collector)) else { return 0 };
    let gen = match arg(snippet) {
        "" => None,
        name => {
            let f = match field(h, name) {
                Some(f) => f,
                None => return 0,
            };
            match ok(SnippetGenerator::create(&searcher, &*q, f)) {
                Some(g) => Some(g),
                None => return 0,
            }
        }
    };
    let mut hits = Vec::new();
    for (score, addr) in top.into_iter().take(limit as usize) {
        let Some(doc) = ok(searcher.doc::<TantivyDocument>(addr)) else { return 0 };
        let mut fields = Vec::new();
        for (f, v) in doc.field_values() {
            let name = h.schema.get_field_name(f).to_string();
            let val = if let Some(s) = v.as_str() {
                Val::Text(s.to_string())
            } else if let Some(i) = v.as_i64() {
                Val::Int(i)
            } else if let Some(x) = v.as_f64() {
                Val::Real(x)
            } else {
                continue;
            };
            fields.push((name, val));
        }
        // Adjacent highlights (one per CJK character) become one; the text
        // itself is escaped, so `</b><b>` can only be markup.
        let snippet = gen.as_ref()
            .map(|g| g.snippet_from_doc(&doc).to_html().replace("</b><b>", ""))
            .unwrap_or_default();
        hits.push(Hit { score, snippet, fields });
    }
    clear_error();
    boxed(hits)
}

/// The number of documents matching `query` (see `leefts_search`).
#[no_mangle]
pub extern "C" fn leefts_count(idx: u64, query: *const c_char, fields: *const c_char,
                               flags: u64) -> u64 {
    // SAFETY: `idx` is a live index handle.
    let h = unsafe { get::<Handle>(idx) };
    let Some(p) = parser(h, arg(fields), flags & 1 != 0) else { return 0 };
    let Some(q) = ok(p.parse_query(arg(query))) else { return 0 };
    ok(h.reader.searcher().search(&q, &Count)).map(|n| n as u64).unwrap_or(0)
}

fn hits<'a>(p: u64) -> &'a Vec<Hit> {
    // SAFETY: `p` is a live hit list.
    unsafe { get::<Vec<Hit>>(p) }
}

fn hit_field(p: u64, i: u64, j: u64) -> Option<&'static (String, Val)> {
    hits(p).get(i as usize)?.fields.get(j as usize)
}

#[no_mangle]
pub extern "C" fn leefts_hits_count(p: u64) -> u64 {
    hits(p).len() as u64
}

#[no_mangle]
pub extern "C" fn leefts_hit_score(p: u64, i: u64) -> u64 {
    hits(p).get(i as usize).map(|h| (h.score as f64).to_bits()).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn leefts_hit_snippet(p: u64, i: u64) -> *const c_char {
    out(hits(p).get(i as usize).map(|h| h.snippet.as_str()).unwrap_or(""))
}

#[no_mangle]
pub extern "C" fn leefts_hit_field_count(p: u64, i: u64) -> u64 {
    hits(p).get(i as usize).map(|h| h.fields.len() as u64).unwrap_or(0)
}

#[no_mangle]
pub extern "C" fn leefts_hit_field_name(p: u64, i: u64, j: u64) -> *const c_char {
    out(hit_field(p, i, j).map(|f| f.0.as_str()).unwrap_or(""))
}

/// 1 text, 2 int, 3 real.
#[no_mangle]
pub extern "C" fn leefts_hit_field_kind(p: u64, i: u64, j: u64) -> u64 {
    match hit_field(p, i, j).map(|f| &f.1) {
        Some(Val::Text(_)) => 1,
        Some(Val::Int(_)) => 2,
        Some(Val::Real(_)) => 3,
        None => 0,
    }
}

#[no_mangle]
pub extern "C" fn leefts_hit_text(p: u64, i: u64, j: u64) -> *const c_char {
    match hit_field(p, i, j).map(|f| &f.1) {
        Some(Val::Text(s)) => out(s),
        _ => out(""),
    }
}

#[no_mangle]
pub extern "C" fn leefts_hit_int(p: u64, i: u64, j: u64) -> u64 {
    match hit_field(p, i, j).map(|f| &f.1) {
        Some(Val::Int(v)) => *v as u64,
        _ => 0,
    }
}

#[no_mangle]
pub extern "C" fn leefts_hit_real(p: u64, i: u64, j: u64) -> u64 {
    match hit_field(p, i, j).map(|f| &f.1) {
        Some(Val::Real(x)) => x.to_bits(),
        _ => 0,
    }
}

#[no_mangle]
pub extern "C" fn leefts_hits_free(p: u64) {
    if p != 0 {
        // SAFETY: `p` is a hit list not used again.
        drop(unsafe { take::<Vec<Hit>>(p) });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn toks(s: &str) -> Vec<String> {
        let mut t = CjkTokenizer::default();
        let mut st = t.token_stream(s);
        let mut v = Vec::new();
        while st.advance() {
            v.push(st.token().text.clone());
        }
        v
    }

    #[test]
    fn cjk_tokens() {
        assert_eq!(toks("Lee 語言v2, 全文檢索!"), ["Lee", "語", "言", "v2", "全", "文", "檢", "索"]);
        assert_eq!(toks(""), Vec::<String>::new());
        assert_eq!(toks("日本語のテキスト"), ["日", "本", "語", "の", "テ", "キ", "ス", "ト"]);
    }
}
