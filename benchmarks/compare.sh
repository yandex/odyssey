#!/bin/sh
set -eu

. "${BENCH_CONFIG:-../bench.conf}"
export RESULTS_DATABASE_URL
read -r baseline < ../results/baseline/ids
read -r candidate < ../results/candidate/ids
../bin/baseline-analysis \
  -baseline "$baseline" -candidate "$candidate" \
  -threshold-percent "$THRESHOLD_PERCENT"
