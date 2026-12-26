#!/bin/sh
# Runs the PostgreSQL tests (pgtest/*.lee) against a throwaway server: a new
# cluster in build/pgdata on port 54329 (or $LEEDB_PG_URL if set, then no
# server is started). Each test runs with `lee run` and as a `lee build`
# executable; both must print the file's `-- expect:` lines.
# Needs PostgreSQL's server binaries (initdb, pg_ctl) on PATH or from
# Homebrew (postgresql@18), and libpq.
set -e
export LC_ALL=C   # postgres on macOS refuses to start ("became multithreaded") without it
cd "$(dirname "$0")/.."
started=""
if [ -z "$LEEDB_PG_URL" ]; then
  for d in /opt/homebrew/opt/postgresql@18/bin /usr/local/opt/postgresql@18/bin \
           /opt/homebrew/opt/postgresql@17/bin /usr/local/opt/postgresql@17/bin; do
    [ -x "$d/pg_ctl" ] && PATH="$d:$PATH" && break
  done
  command -v pg_ctl >/dev/null || { echo "pg_ctl not found (install PostgreSQL)"; exit 2; }
  rm -rf build/pgdata
  mkdir -p build
  initdb -D build/pgdata -U leedb --auth=trust -E UTF8 --locale=C >build/pg-initdb.log
  pg_ctl -D build/pgdata -o "-p 54329 -k /tmp -c listen_addresses=localhost" -l build/pg.log -w start >/dev/null
  started=1
  createdb -h localhost -p 54329 -U leedb leedb_test
  LEEDB_PG_URL="postgresql://leedb@localhost:54329/leedb_test"
fi
stop() { [ -n "$started" ] && pg_ctl -D build/pgdata -m fast -w stop >/dev/null; }
trap stop EXIT
fail=0
for t in pgtest/*.lee; do
  n=$(basename "$t" .lee)
  grep '^-- expect: ' "$t" | sed 's/^-- expect: //' > "build/$n.expect"
  lee run "$t" "$LEEDB_PG_URL" > "build/$n.vm" 2>&1 || true
  lee build -o "build/$n" "$t" && "./build/$n" "$LEEDB_PG_URL" > "build/$n.native" 2>&1 || true
  for m in vm native; do
    if diff -u "build/$n.expect" "build/$n.$m" > "build/$n.$m.diff"; then
      echo "$n ($m) ok"
    else
      echo "$n ($m) FAILED"; cat "build/$n.$m.diff"; fail=1
    fi
  done
done
exit $fail
