#!/usr/bin/env bash
# Builds the app and tests with sanitizers and runs every test; fails on any
# sanitizer report.
#   scripts/sanitize.sh            # ASan+UBSan, then TSan
#   scripts/sanitize.sh asan       # just ASan+UBSan (build-asan/)
#   scripts/sanitize.sh tsan       # just TSan (build-tsan/)
# Leaks inside system libraries (GTK, fontconfig, libmpv, ...) are suppressed
# in scripts/sanitizers/lsan.supp; ours are not.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WHICH="${1:-all}"
SUPP="$ROOT/scripts/sanitizers"

run() {
  local name="$1" flags="$2" dir="$ROOT/build-$1" cxx="${3:-}" scale="${4:-4}"
  echo "sanitize: building $name ($flags${cxx:+, $cxx}) in $dir"
  local compiler=()
  [ -n "$cxx" ] && compiler=(-DCMAKE_CXX_COMPILER="$cxx")
  cmake -S "$ROOT" -B "$dir" -DCMAKE_BUILD_TYPE=Debug -DTV_CPP_SANITIZE="$flags" "${compiler[@]}" >/dev/null
  cmake --build "$dir" -j"$(nproc)" >"$dir/build.log" 2>&1 || { tail -30 "$dir/build.log" >&2; return 1; }
  echo "sanitize: running tests under $name"
  local log="$dir/sanitize.log"
  # Sanitized threads start and run several times slower: stretch the tests'
  # wait limits (never what they measure).
  if ! (cd "$dir" && TV_CPP_TEST_TIME_SCALE="$scale" ctest --output-on-failure -j"$(nproc)" >"$log" 2>&1); then
    grep -E "ERROR: (Address|Leak|Thread|Undefined)Sanitizer|runtime error:|WARNING: ThreadSanitizer|Failed|\*\*\*" "$log" | head -40 >&2 || true
    echo "sanitize: $name FAILED (full log: $log)" >&2
    return 1
  fi
  if grep -qE "ERROR: (Address|Leak|Thread)Sanitizer|runtime error:|WARNING: ThreadSanitizer" "$log"; then
    grep -E "ERROR: (Address|Leak|Thread)Sanitizer|runtime error:|WARNING: ThreadSanitizer" "$log" | head -20 >&2
    echo "sanitize: $name reported problems (full log: $log)" >&2
    return 1
  fi
  echo "sanitize: $name clean"
}

export ASAN_OPTIONS="detect_leaks=1:abort_on_error=1:strict_string_checks=1:detect_stack_use_after_return=1"
export LSAN_OPTIONS="suppressions=$SUPP/lsan.supp:print_suppressions=0"
export UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1"
# addr2line: llvm-symbolizer 21 crashes on some distro libraries.
export TSAN_OPTIONS="suppressions=$SUPP/tsan.supp:halt_on_error=1:second_deadlock_stack=1:external_symbolizer_path=$(command -v addr2line)"

# TSan builds with clang when it is installed: GCC 15's TSan runtime can
# deadlock inside itself once libmpv has started its ~30 threads.
TSAN_CXX="$(command -v clang++ || true)"

status=0
case "$WHICH" in
  asan) run asan "address,undefined" || status=1 ;;
  tsan) run tsan "thread" "$TSAN_CXX" 10 || status=1 ;;
  all)
    run asan "address,undefined" || status=1
    run tsan "thread" "$TSAN_CXX" 10 || status=1
    ;;
  *) echo "usage: $0 [asan|tsan|all]" >&2; exit 2 ;;
esac
exit $status
