#!/usr/bin/env bash
set -euo pipefail

/odyssey/test/injection-points-off/runner.sh

if [[ ${BUILD_TYPE:-} == *tsan* ]]; then
	exec setarch "$(uname -m)" -R /odyssey/build/sources/odyssey_test "$@"
else
	exec /odyssey/build/sources/odyssey_test "$@"
fi
