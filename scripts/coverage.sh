#!/usr/bin/env bash
# Builds the tests with gcov instrumentation in build-coverage/, runs them and
# prints line coverage per source file (src/ only). No extra tools needed.
#   scripts/coverage.sh            # report
#   scripts/coverage.sh --min 85   # also fail if total line coverage < 85%
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${ROOT}/build-coverage"
MIN=""
if [[ "${1:-}" == "--min" ]]; then MIN="${2:?--min needs a percentage}"; fi

cmake -S "$ROOT" -B "$BUILD" -DTV_CPP_COVERAGE=ON -DCMAKE_BUILD_TYPE=Debug >/dev/null
find "$BUILD" -name '*.gcda' -delete 2>/dev/null || true
cmake --build "$BUILD" -j"$(nproc)" --target tv_core_tests >/dev/null
find "$BUILD" -name '*.gcda' -delete
# Serial: parallel test processes would race on the same .gcda files.
(cd "$BUILD" && ctest --output-on-failure >/dev/null) || {
  echo "tests failed; run ctest in $BUILD for details" >&2; exit 1; }

OUT="$BUILD/gcov-json"
rm -rf "$OUT" && mkdir -p "$OUT"
find "$BUILD/CMakeFiles" "$BUILD/tests" -name '*.gcda' -print0 |
  (cd "$OUT" && xargs -0 gcov --json-format --preserve-paths >/dev/null 2>&1 || true)

python3 - "$ROOT" "$OUT" "$MIN" <<'PY'
import glob, gzip, json, os, sys
root, out, minimum = sys.argv[1], sys.argv[2], sys.argv[3]
src = os.path.join(root, "src") + os.sep
lines = {}  # file -> {line: hit?}
for path in glob.glob(os.path.join(out, "*.gcov.json.gz")):
    with gzip.open(path, "rt") as f:
        data = json.load(f)
    for entry in data.get("files", []):
        name = os.path.normpath(os.path.join(data.get("current_working_directory", ""), entry["file"]))
        if not name.startswith(src):
            continue
        seen = lines.setdefault(os.path.relpath(name, root), {})
        for line in entry.get("lines", []):
            n = line["line_number"]
            seen[n] = seen.get(n, False) or line["count"] > 0
total_hit = total = 0
rows = []
for name, seen in sorted(lines.items()):
    if not seen:
        continue  # header with no executable lines
    hit = sum(seen.values())
    total_hit += hit
    total += len(seen)
    rows.append((name, hit, len(seen)))
width = max(len(r[0]) for r in rows) if rows else 10
for name, hit, count in rows:
    print(f"{name:<{width}}  {100.0 * hit / count:6.1f}%  ({hit}/{count})")
pct = 100.0 * total_hit / total if total else 0.0
print(f"{'TOTAL':<{width}}  {pct:6.1f}%  ({total_hit}/{total})")
if minimum and pct < float(minimum):
    print(f"coverage {pct:.1f}% is below the required {minimum}%", file=sys.stderr)
    sys.exit(1)
PY
