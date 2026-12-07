#!/usr/bin/env bash
# Every gate, in order, as before a commit that touches threads, the UI or
# start-up:
#
#   1. build with warnings as errors (build/)
#   2. every test: unit, UI (Xvfb), logging guard, app smoke
#   3. ASan+UBSan and TSan builds, every test, no reports (scripts/sanitize.sh)
#   4. coverage floors (scripts/coverage.sh)
#   5. playback performance and the UI thread's stall budget (scripts/perf_smoke.sh)
#
#   scripts/check_all.sh            # everything (sanitizers take a while)
#   scripts/check_all.sh --quick    # 1, 2 and 5 only
#
# Floors: model and controllers 85%, views and presenter 75%, all 80%.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
QUICK=0
[[ "${1:-}" == "--quick" ]] && QUICK=1

results=()
failed=0
step() {  # step <name> <command...>
  local name="$1"
  shift
  echo
  echo "==== ${name}"
  local started=$SECONDS
  if "$@"; then
    results+=("PASS  ${name} ($((SECONDS - started)) s)")
  else
    results+=("FAIL  ${name}")
    failed=1
  fi
}

build() {
  cmake -S "$ROOT" -B "$ROOT/build" -DTV_CPP_WERROR=ON >/dev/null &&
    cmake --build "$ROOT/build" -j"$(nproc)"
}
tests() { (cd "$ROOT/build" && ctest -j"$(nproc)" --output-on-failure); }

step "build (warnings are errors)" build
step "tests (unit, UI, app smoke)" tests
if [[ "$QUICK" == 0 ]]; then
  step "sanitizers (ASan+UBSan, TSan)" "$ROOT/scripts/sanitize.sh" all
  step "coverage floors" "$ROOT/scripts/coverage.sh" --min 80 --min-core 85 --min-ui 75
fi
step "playback performance" "$ROOT/scripts/perf_smoke.sh"

echo
echo "==== summary"
printf '%s\n' "${results[@]}"
exit "$failed"
