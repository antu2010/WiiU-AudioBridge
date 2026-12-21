#!/usr/bin/env bash
# AudioBridge host tests: core (registry, ownership, mixer, resampler, ducking, microphone fan-out, lifecycle,
# threaded stress) and the client SDK. Needs only g++. Each suite runs under AddressSanitizer + UBSan; the core also
# under ThreadSanitizer. Usage: bash tests/host/run_tests.sh
set -u
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
OUT="${OUT:-$HERE/build}"
mkdir -p "$OUT"
CXX="${CXX:-g++}"
FLAGS="-std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter -pthread -I$HERE"
rc=0
run() {  # name, extra flags, sources...
  local name="$1" extra="$2"; shift 2
  if $CXX $FLAGS $extra "$@" -o "$OUT/$name" 2>"$OUT/$name.log" && "$OUT/$name"; then :; else echo "FAILED: $name (see $OUT/$name.log)"; cat "$OUT/$name.log" | head -20; rc=1; fi
}
run test_core_asan "-fsanitize=address,undefined" "$ROOT/core/ab_core.cpp" "$ROOT/core/ab_util.cpp" "$HERE/test_core.cpp"
run test_core_tsan "-fsanitize=thread -Wno-tsan"   "$ROOT/core/ab_core.cpp" "$ROOT/core/ab_util.cpp" "$HERE/test_core.cpp"
run test_sdk_asan  "-fsanitize=address,undefined -DAB_SDK_HOST" "$ROOT/core/ab_core.cpp" "$ROOT/core/ab_util.cpp" "$ROOT/sdk/src/audiobridge_client.cpp" "$HERE/test_sdk.cpp"
run test_sdlog_asan "-fsanitize=address,undefined" "$HERE/test_sdlog.cpp"
bash "$ROOT/tools/check-exports.sh" || rc=1
exit $rc
