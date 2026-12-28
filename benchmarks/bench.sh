#!/bin/sh
set -eu
umask 077

. "${BENCH_CONFIG:-../bench.conf}"
export RESULTS_DATABASE_URL

case "${1:-}" in
  '')
    echo 'Usage: sh bench.sh NAME or sh bench.sh ci COMMIT OUTPUT_DIR' >&2
    exit 1
    ;;
  ci)
    ODYSSEY_COMMIT="${2:?Pass the tested commit}"
    series="${3:?Pass the output directory}"
    ;;
  *)
    series=../results/$1
    ;;
esac

STAND="${STAND:-${ENVIRONMENT:-}}"
: "${STAND:?Set STAND}"
: "${ODYSSEY_COMMIT:?Set ODYSSEY_COMMIT}"
: "${RESULTS_DATABASE_URL:?Set RESULTS_DATABASE_URL}"
: "${DURATION:?Set DURATION}"
if ! [ "$DURATION" -ge 1 ] || ! [ "$DURATION" -le 86400 ]; then
  echo 'DURATION must be an integer between 1 and 86400 seconds.' >&2
  exit 1
fi

progress="${PROGRESS:-5}"
if [ "$DURATION" -lt 5 ] && [ -z "${PROGRESS:-}" ]; then
  progress=1
fi

benchmark_runs="${BENCHMARK_RUNS:-6}"
if [ -n "${DIRECT_PG_BASELINE:-}" ]; then
  direct_baseline="$DIRECT_PG_BASELINE"
elif [ "${1:-}" = ci ]; then
  direct_baseline=1
else
  direct_baseline=0
fi
direct_baseline_runs="${DIRECT_PG_BASELINE_RUNS:-3}"
if ! [ "$benchmark_runs" -ge 1 ] || ! [ "$benchmark_runs" -le 100 ]; then
  echo 'BENCHMARK_RUNS must be an integer between 1 and 100.' >&2
  exit 1
fi
if [ "$direct_baseline" != 0 ] && [ "$direct_baseline" != 1 ]; then
  echo 'DIRECT_PG_BASELINE must be 0 or 1.' >&2
  exit 1
fi
if ! [ "$direct_baseline_runs" -ge 1 ] || ! [ "$direct_baseline_runs" -le 100 ]; then
  echo 'DIRECT_PG_BASELINE_RUNS must be an integer between 1 and 100.' >&2
  exit 1
fi
if ! [ "$progress" -ge 1 ] || ! [ "$progress" -le "$DURATION" ]; then
  echo 'PROGRESS must be an integer between 1 and DURATION.' >&2
  exit 1
fi

mkdir -p ../results
mkdir "$series"
cp "${ODYSSEY_CONFIG_SNAPSHOT:-$ODYSSEY_CONFIG}" "$series/odyssey.conf"
PGCONNECT_TIMEOUT="${PGCONNECT_TIMEOUT:-5}" \
  psql -w -X -v ON_ERROR_STOP=1 "${WORKLOAD_DATABASE_URL:-$RESULTS_DATABASE_URL}" -c \
  'COPY (SELECT name, setting, unit FROM pg_settings ORDER BY name) TO STDOUT WITH CSV HEADER' > "$series/postgres.csv"

run_series() {
  root="$1"
  endpoint="$2"
  host="$3"
  port="$4"
  count="$5"

  mkdir -p "$root"
  : > "$root/groups"
  i=1
  while [ "$i" -le "$count" ]; do
    echo "$endpoint $i/$count"
    ../bin/worker \
      -agents "$AGENTS" -host "$host" -port "$port" \
      -db benchmark -user benchmark \
      -clients "$CLIENTS" -duration "$DURATION" -progress "$progress" \
      -endpoint "$endpoint" \
      -stand "$STAND" -commit-hash "$ODYSSEY_COMMIT" \
      -odyssey-config "$series/odyssey.conf" \
      -postgres-config "$series/postgres.csv" \
      -artifacts-dir "$root/$i" > "$root/$i.log" 2>&1 || {
        cat "$root/$i.log"
        exit 1
      }
    ls "$root/$i" >> "$root/groups"
    i=$((i + 1))
  done
  paste -sd, "$root/groups" > "$root/ids"
}

if [ "$direct_baseline" -eq 1 ]; then
  direct_host="${POSTGRES_HOST:-$ODYSSEY_HOST}"
  direct_port="${POSTGRES_PORT:-5432}"
  run_series "$series/direct-pg" direct-pg "$direct_host" "$direct_port" "$direct_baseline_runs"
fi

run_series "$series" odyssey "$ODYSSEY_HOST" "${ODYSSEY_PORT:-6432}" "$benchmark_runs"

if [ "$direct_baseline" -eq 1 ]; then
  ../bin/direct-baseline-analysis \
    -baseline "$(cat "$series/direct-pg/ids")" \
    -candidate "$(cat "$series/ids")" \
    -output "$series/direct-pg-overhead.json" || {
      cat "$series/direct-pg-overhead.json" 2>/dev/null || true
      exit 1
    }
fi
