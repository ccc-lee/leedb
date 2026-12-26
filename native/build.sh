#!/bin/sh
# Builds the tantivy layer (native/fts, Rust) for leedb's Search module and
# copies it to native/lib/: libleefts.a for `lee build`, libleefts.so for
# `lee run` / `lee test` (a .dylib on macOS under the same name: dlopen does
# not mind). Needs cargo; the first build downloads tantivy from crates.io.
# Jobs are limited to keep memory use low; override with CARGO_BUILD_JOBS.
set -e
cd "$(dirname "$0")/fts"
CARGO_BUILD_JOBS=${CARGO_BUILD_JOBS:-2} cargo build --release
mkdir -p ../lib
cp target/release/libleefts.a ../lib/libleefts.a
if [ -f target/release/libleefts.dylib ]; then
  cp target/release/libleefts.dylib ../lib/libleefts.so
else
  cp target/release/libleefts.so ../lib/libleefts.so
fi
echo "built native/lib/libleefts.a and native/lib/libleefts.so"
