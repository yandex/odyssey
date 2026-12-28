#!/bin/sh
set -eu

. ../bench.conf
export RESULTS_DATABASE_URL
name=$ODYSSEY_COMMIT-$(date +%Y%m%d-%H%M%S)
warmup=../results/$name-warmup

mkdir -p "$warmup"
psql "$RESULTS_DATABASE_URL" -X -v ON_ERROR_STOP=1 -c \
  'COPY (SELECT name, setting, unit FROM pg_settings ORDER BY name) TO STDOUT WITH CSV HEADER' \
  > "$warmup/postgres.csv"
../bin/worker -agents "$AGENTS" -host "$ODYSSEY_HOST" -port "${ODYSSEY_PORT:-6432}" \
  -db benchmark -user benchmark -clients "$CLIENTS" -duration "${WARMUP:-30}" -progress 1 \
  -stand "$STAND-warmup" -commit-hash "$ODYSSEY_COMMIT" \
  -odyssey-config "$ODYSSEY_CONFIG" -postgres-config "$warmup/postgres.csv" \
  -artifacts-dir "$warmup"
sh bench.sh "$name"
read -r candidate < "../results/$name/ids"
../bin/baseline-analysis -candidate "$candidate" -threshold-percent "$THRESHOLD_PERCENT"
