#!/bin/sh
set -eu
umask 077

: "${1:?Usage: sh ci.sh COMMIT}"
commit=$(git rev-parse --verify --end-of-options "$1^{commit}")
BENCH_CONFIG="${BENCH_CONFIG:-$HOME/.config/odyssey/bench.conf}"
export BENCH_CONFIG
. "$BENCH_CONFIG"
: "${ODYSSEY_CONFIG:?Set ODYSSEY_CONFIG in the runner configuration}"
: "${ODYSSEY_HOST:?Set ODYSSEY_HOST in the runner configuration}"
: "${RESULTS_DATABASE_URL:?Set RESULTS_DATABASE_URL in the runner configuration}"

# CI runs a direct PostgreSQL control series alongside the Odyssey series.
DIRECT_PG_BASELINE="${DIRECT_PG_BASELINE:-1}"
export DIRECT_PG_BASELINE

mkdir -p ../results/ci
run_dir=$(mktemp -d "../results/ci/$commit.XXXXXXXX")
printf '%s\n' "$commit" > "$run_dir/commit"
printf 'Benchmark files are in %s\n' "$run_dir"

scratch=$(mktemp -d "${RUNNER_TEMP:-/tmp}/odyssey-benchmark.XXXXXXXX")
worktree="$scratch/source"
odyssey_pid=
cleanup() {
  if [ -n "$odyssey_pid" ] && kill -s TERM "$odyssey_pid" 2>/dev/null; then
    remaining=35
    while kill -0 "$odyssey_pid" 2>/dev/null && [ "$remaining" -gt 0 ]; do
      sleep 1
      remaining=$((remaining - 1))
    done
    if [ "$remaining" -eq 0 ] && kill -s KILL "$odyssey_pid" 2>/dev/null; then
      echo "Odyssey did not stop after 35 seconds. Sent SIGKILL to PID $odyssey_pid." >&2
    fi
    wait "$odyssey_pid" 2>/dev/null || true
  fi
  if [ -d "$worktree" ]; then
    git worktree remove --force "$worktree"
  fi
  rmdir "$scratch"
}

compare_with_baseline() {
  if [ -z "${BASELINE_IDS:-}" ]; then
    echo 'BASELINE_IDS is not set, comparison skipped'
    return
  fi
  code=0
  ../bin/baseline-analysis -baseline "$BASELINE_IDS" \
    -candidate "$(cat "$run_dir/bench/ids")" \
    -threshold-percent "${THRESHOLD_PERCENT:-10}" \
    -database-url "$RESULTS_DATABASE_URL" \
    -output "$run_dir/comparison.json" || code=$?
  if [ "$code" -ge 4 ]; then
    exit "$code"
  fi
  cat "$run_dir/comparison.json"
}

trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

git worktree add --detach "$worktree" "$commit"
make -C "$worktree" build_release

port_status=0
pg_isready -q -h "$ODYSSEY_HOST" -p 6432 -d benchmark -U benchmark -t 2 || port_status=$?
if [ "$port_status" -ne 2 ]; then
  echo "Expected no PostgreSQL server at $ODYSSEY_HOST:6432 (pg_isready exit $port_status)" >&2
  exit 1
fi

"$worktree/build/sources/odyssey" "$ODYSSEY_CONFIG" > "$run_dir/odyssey.log" 2>&1 &
odyssey_pid=$!

attempt=0
while kill -0 "$odyssey_pid" 2>/dev/null && [ "$attempt" -lt 30 ]; do
  if PGCONNECT_TIMEOUT=2 PGSSLMODE=disable timeout -k 1s 5s psql -w -XAt \
    -h "$ODYSSEY_HOST" -p 6432 -d benchmark -U benchmark \
    -c 'SELECT 1' > "$run_dir/readiness.log" 2>&1 &&
    kill -0 "$odyssey_pid" 2>/dev/null; then
    sh bench.sh ci "$commit" "$run_dir/bench"
    compare_with_baseline
    exit 0
  fi
  attempt=$((attempt + 1))
  sleep 1
done

echo "Odyssey did not become ready at $ODYSSEY_HOST:6432" >&2
if [ -f "$run_dir/readiness.log" ]; then
  cat "$run_dir/readiness.log" >&2
fi
exit 1
