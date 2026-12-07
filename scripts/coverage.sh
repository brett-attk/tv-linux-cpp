#!/usr/bin/env bash
# Builds everything with gcov instrumentation in build-coverage/, runs every
# test (unit tests, and the UI tests under Xvfb when it is installed) and
# prints line coverage per source file, in two groups:
#   core  model, infra and the controllers (no GTK widgets)
#   ui    views, the main presenter and app start-up
# Files no test reaches are listed at 0%, so gaps cannot hide.
#   scripts/coverage.sh                              # report
#   scripts/coverage.sh --min-core 85 --min-ui 60    # also fail below these
#   scripts/coverage.sh --min 85                     # whole-project floor
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="${ROOT}/build-coverage"
MIN="" MIN_CORE="" MIN_UI=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --min) MIN="${2:?--min needs a percentage}"; shift 2 ;;
    --min-core) MIN_CORE="${2:?--min-core needs a percentage}"; shift 2 ;;
    --min-ui) MIN_UI="${2:?--min-ui needs a percentage}"; shift 2 ;;
    *) echo "usage: $0 [--min N] [--min-core N] [--min-ui N]" >&2; exit 2 ;;
  esac
done

cmake -S "$ROOT" -B "$BUILD" -DTV_CPP_COVERAGE=ON -DCMAKE_BUILD_TYPE=Debug >/dev/null
cmake --build "$BUILD" -j"$(nproc)" >/dev/null
find "$BUILD" -name '*.gcda' -delete
# Serial: parallel test processes would race on the same .gcda files.
(cd "$BUILD" && ctest --output-on-failure >"$BUILD/coverage-tests.log" 2>&1) || {
  tail -30 "$BUILD/coverage-tests.log" >&2
  echo "tests failed; see $BUILD/coverage-tests.log" >&2; exit 1; }

OUT="$BUILD/gcov-json"
rm -rf "$OUT" && mkdir -p "$OUT"
# Every object file the current build compiles, run or not: gcov reports
# never-run code as 0 hits. The list comes from compile_commands.json, not
# from the directory: objects of sources a target no longer builds stay on
# disk, and their notes describe old versions of the code.
python3 - "$BUILD" <<'PY' |
import json, os, sys
build = sys.argv[1]
for entry in json.load(open(os.path.join(build, "compile_commands.json"))):
    # "output" is relative to the top of the build tree (CMake), not always
    # to the entry's "directory" (it is not for targets in subdirectories).
    for base in (build, entry["directory"]):
        notes = os.path.splitext(os.path.join(base, entry["output"]))[0] + ".gcno"
        if os.path.exists(notes):
            if "/_deps/" not in notes:
                sys.stdout.write(notes + "\0")
            break
PY
  (cd "$OUT" && xargs -0 gcov --json-format --preserve-paths >/dev/null 2>&1 || true)

python3 - "$ROOT" "$OUT" "$MIN" "$MIN_CORE" "$MIN_UI" <<'PY'
import glob, gzip, json, os, sys
root, out, minimum, min_core, min_ui = sys.argv[1:6]
src = os.path.join(root, "src") + os.sep
UI = ("src/view/", "src/presenter/main_presenter.", "src/app.", "src/main.",
      "src/infra/theme.", "src/infra/app_icon.", "src/infra/perf.",
      "src/infra/glib_log_bridge.")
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
groups = {"core": [0, 0], "ui": [0, 0]}
rows = []
for name, seen in sorted(lines.items()):
    if not seen:
        continue  # header with no executable lines
    hit = sum(seen.values())
    group = "ui" if name.startswith(UI) else "core"
    groups[group][0] += hit
    groups[group][1] += len(seen)
    rows.append((group, name, hit, len(seen)))
width = max(len(r[1]) for r in rows) if rows else 10
def pct(hit, count):
    return 100.0 * hit / count if count else 0.0
for group in ("core", "ui"):
    print(f"-- {group}")
    for g, name, hit, count in rows:
        if g == group:
            print(f"{name:<{width}}  {pct(hit, count):6.1f}%  ({hit}/{count})")
    h, c = groups[group]
    print(f"{group.upper() + ' TOTAL':<{width}}  {pct(h, c):6.1f}%  ({h}/{c})")
th = sum(g[0] for g in groups.values())
tc = sum(g[1] for g in groups.values())
print(f"{'TOTAL':<{width}}  {pct(th, tc):6.1f}%  ({th}/{tc})")
fail = False
for label, floor, (h, c) in (("total", minimum, (th, tc)),
                             ("core", min_core, groups["core"]),
                             ("ui", min_ui, groups["ui"])):
    if floor and pct(h, c) < float(floor):
        print(f"{label} coverage {pct(h, c):.1f}% is below the required {floor}%", file=sys.stderr)
        fail = True
sys.exit(1 if fail else 0)
PY
