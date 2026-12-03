#!/usr/bin/env bash
# mayhem/test.sh — RUN the known-answer tests of the Flutter standard codec (built by build.sh).
# Upstream's own tests are Dart (flutter test) and need the Flutter SDK; the C++ layer has none, so
# this asserts exact wire bytes / decoded values of the codec the platform channel uses.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${SRC:=/mayhem}"
cd "$SRC"
# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}

RUNNER="$SRC/mayhem/build/codec_test"
if [ ! -x "$RUNNER" ]; then
  echo "missing $RUNNER — mayhem/build.sh did not build it" >&2
  emit_ctrf "codec-kat" 0 1 0
  exit 1
fi
out="$("$RUNNER" 2>&1)"; rc=$?
echo "$out"
passed=$(grep -c '^PASS ' <<<"$out")
failed=$(grep -c '^FAIL ' <<<"$out")
EXPECTED=16
# a runner that printed fewer results than expected (or exited non-zero) is a failure too
if [ "$rc" -ne 0 ] || [ $((passed + failed)) -ne "$EXPECTED" ]; then
  failed=$(( EXPECTED - passed > failed ? EXPECTED - passed : failed ))
  [ "$failed" -gt 0 ] || failed=1
fi
emit_ctrf "codec-kat" "$passed" "$failed" 0
