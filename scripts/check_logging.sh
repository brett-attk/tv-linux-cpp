#!/usr/bin/env bash
# Fails if code bypasses the logger (src/infra/log.hpp). Run by ctest.
set -uo pipefail
ROOT="${1:-$(cd "$(dirname "$0")/.." && pwd)}"
cd "$ROOT/src" || exit 2

status=0
check() {
  local what="$1" pattern="$2"
  shift 2
  local hits
  hits="$(grep -rnE --include='*.cpp' --include='*.hpp' "$pattern" . "$@")"
  if [[ -n "$hits" ]]; then
    echo "error: $what" >&2
    echo "$hits" >&2
    status=1
  fi
}

check "legacy logging API (use TV_LOG_* from infra/log.hpp)" \
  '\blog_(info|warning|error|exception)\(|infra/logging\.hpp'
# main.cpp keeps a last-resort "Fatal:" line on stderr.
check "direct stdout/stderr output (use TV_LOG_*)" \
  'std::(cout|cerr|clog)\b|\b(g_print|g_printerr|puts)\(' --exclude=main.cpp
# perf.cpp prints the PERF_* lines that scripts/perf_smoke.sh parses.
check "printf-family output (use TV_LOG_*)" \
  '(^|[^a-z_])f?printf\(' --exclude=perf.cpp

if [[ $status -eq 0 ]]; then
  echo "logging check passed"
fi
exit $status
