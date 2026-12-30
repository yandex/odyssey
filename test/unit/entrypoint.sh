#!/usr/bin/env bash
set -euo pipefail

# tsan rejects the mmap layout randomized by newer kernels, so tsan
# binaries (the odyssey daemon and the test binary) run without ASLR
run=()
if [[ ${BUILD_TYPE:-} == *tsan* ]]; then
	run=(setarch "$(uname -m)" -R)
fi

"${run[@]}" /odyssey/test/injection-points-off/runner.sh
exec "${run[@]}" /odyssey/build/sources/odyssey_test "$@"
