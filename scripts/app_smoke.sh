#!/usr/bin/env bash
# App smoke test: the real tv-cpp binary on a virtual display, a temporary
# profile and a synthetic local stream. Checks that the app starts, plays
# (frames rendered), keeps its UI thread within budget, quits cleanly on
# SIGTERM with exit status 0, saves its files, and logs no errors.
#
#   scripts/app_smoke.sh [path/to/tv-cpp]
#
# Exit 77 (ctest: skipped) when ffmpeg or xvfb-run is missing.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${1:-${ROOT}/build/tv-cpp}"
PLAY_SECS="${SMOKE_PLAY_SECS:-4}"
MAX_STALL_MS="${SMOKE_MAX_STALL_MS:-50}"

say() { echo "app_smoke: $*"; }
die() { echo "app_smoke: FAIL: $*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

have ffmpeg || { say "ffmpeg not installed; skipping"; exit 77; }
have xvfb-run || { say "xvfb-run not installed; skipping"; exit 77; }
have dbus-run-session || { say "dbus-run-session not installed; skipping"; exit 77; }
[[ -x "$BIN" ]] || die "binary not found: $BIN"

TMP="$(mktemp -d "${TMPDIR:-/tmp}/tv-cpp-smoke.XXXXXX")"
# Every process this script signals is one it started: the app is looked up
# only among the launcher's descendants, never system-wide, so a tv-cpp the
# user is running (installed or from another build) is never touched.
descendants() {  # descendants <pid>: all PIDs below it, depth first
  local child
  for child in $(pgrep -P "$1" 2>/dev/null); do
    echo "$child"
    descendants "$child"
  done
}
app_pid() {  # the app's PID under the launcher, if it is running yet
  local pid
  for pid in $(descendants "$XVFB_PID"); do
    [[ "$(cat "/proc/${pid}/comm" 2>/dev/null)" == "$(basename "$BIN" | cut -c1-15)" ]] && { echo "$pid"; return; }
  done
}
cleanup() {
  [[ -n "${APP_PID:-}" ]] && kill -KILL "$APP_PID" 2>/dev/null
  if [[ -n "${XVFB_PID:-}" ]] && kill -0 "$XVFB_PID" 2>/dev/null; then
    # The launcher does not stop its Xvfb or bus when killed itself.
    for pid in $(descendants "$XVFB_PID"); do kill -TERM "$pid" 2>/dev/null; done
    kill "$XVFB_PID" 2>/dev/null
  fi
  [[ -n "${FFMPEG_PID:-}" ]] && kill "$FFMPEG_PID" 2>/dev/null
  wait 2>/dev/null
  if [[ -n "${SMOKE_KEEP:-}" ]]; then
    say "kept ${TMP}"
  else
    rm -rf "$TMP"
  fi
}
trap cleanup EXIT

PORT="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')"
STREAM="http://127.0.0.1:${PORT}/smoke.ts"
ffmpeg -hide_banner -loglevel error -nostdin -re \
  -f lavfi -i "testsrc2=size=640x360:rate=30" -f lavfi -i "sine=frequency=440:sample_rate=48000" \
  -c:v libx264 -preset ultrafast -tune zerolatency -pix_fmt yuv420p -g 30 -c:a aac -b:a 64k \
  -f mpegts -listen 1 "$STREAM" >"${TMP}/ffmpeg.log" 2>&1 &
FFMPEG_PID=$!
sleep 0.5
kill -0 "$FFMPEG_PID" 2>/dev/null || die "ffmpeg did not start (${TMP}/ffmpeg.log)"

export XDG_CONFIG_HOME="${TMP}/config" XDG_STATE_HOME="${TMP}/state" XDG_CACHE_HOME="${TMP}/cache"
mkdir -p "${XDG_CONFIG_HOME}/tv-cpp"
cat >"${XDG_CONFIG_HOME}/tv-cpp/channels.json" <<EOF
{ "channels": [ { "id": "smoke001", "name": "Smoke Stream", "url": "${STREAM}", "favorite": false } ] }
EOF
printf '%s\n' '{ "osc_enabled": false }' >"${XDG_CONFIG_HOME}/tv-cpp/settings.json"

LOG="${TMP}/app.log"
say "starting $(basename "$BIN") on a virtual display"
# PERF mode tunes the channel, reports frames and the UI thread's worst hitch.
# Its own session bus: on the user's bus GTK would find a running tv-cpp
# (same application ID), hand it the launch and exit, so the test would never
# run its own instance.
TV_CPP_PERF=1 TV_CPP_PERF_CHANNEL_URL="$STREAM" TV_CPP_LOG="info" GDK_BACKEND=x11 \
  dbus-run-session -- xvfb-run -a -s "-screen 0 1280x720x24 -nolisten tcp" "$BIN" >"$LOG" 2>&1 &
XVFB_PID=$!

APP_PID=""
# Start-up allowance: 15 s, stretched in sanitizer runs.
for _ in $(seq 1 $((150 * ${TV_CPP_TEST_TIME_SCALE:-1}))); do
  kill -0 "$XVFB_PID" 2>/dev/null || { tail -40 "$LOG" >&2; die "the app exited during start-up"; }
  [[ -z "$APP_PID" ]] && APP_PID="$(app_pid)"
  grep -q '^PERF_READY ' "$LOG" && break
  sleep 0.1
done
grep -q '^PERF_READY ' "$LOG" || { tail -40 "$LOG" >&2; die "never became ready"; }
[[ -n "$APP_PID" ]] || die "could not find the app's process"
say "ready ($(sed -n 's/^PERF_READY .*t_ms=\([0-9]*\).*/\1/p' "$LOG" | tail -1) ms); playing for ${PLAY_SECS}s"
sleep "$PLAY_SECS"

say "sending SIGTERM"
kill -TERM "$APP_PID"
STATUS=""
for _ in $(seq 1 $((100 * ${TV_CPP_TEST_TIME_SCALE:-1}))); do
  if ! kill -0 "$APP_PID" 2>/dev/null; then
    break
  fi
  sleep 0.1
done
kill -0 "$APP_PID" 2>/dev/null && die "still running after SIGTERM"
wait "$XVFB_PID"
STATUS=$?
APP_PID=""

FAIL=0
check() {  # check <ok> <message>
  if [[ "$1" == 1 ]]; then
    say "PASS: $2"
  else
    say "FAIL: $2"
    FAIL=1
  fi
}
grep -q 'tv-cpp exiting with status 0' "$LOG"; check "$((! $?))" "quit normally on SIGTERM"
check "$([[ "$STATUS" == 0 ]] && echo 1 || echo 0)" "exit status 0 (was ${STATUS})"
FRAMES="$(grep -c '^PERF_MPV .*fps=[1-9]' "$LOG")"
check "$([[ "$FRAMES" -gt 0 ]] && echo 1 || echo 0)" "frames rendered (${FRAMES} samples with fps > 0)"
STALL="$(grep '^PERF_STALL ' "$LOG" | tail -1 | sed -n 's/.*max_ms=\([0-9]*\).*/\1/p')"
if [[ "${TV_CPP_TEST_TIME_SCALE:-1}" != 1 ]]; then
  # Sanitizer builds run several times slower: they check correctness, the
  # normal run checks timing.
  say "note: UI thread worst hitch ${STALL:-?} ms (not checked: TV_CPP_TEST_TIME_SCALE=${TV_CPP_TEST_TIME_SCALE})"
else
  check "$([[ -n "$STALL" && "$STALL" -le "$MAX_STALL_MS" ]] && echo 1 || echo 0)" \
    "UI thread worst hitch ${STALL:-?} ms <= ${MAX_STALL_MS} ms"
fi
ERRORS="$(grep -E ' (error|critical) +\[' "$LOG" || true)"
check "$([[ -z "$ERRORS" ]] && echo 1 || echo 0)" "no errors in the log"
[[ -n "$ERRORS" ]] && echo "$ERRORS" >&2
grep -q 'still running at exit' "$LOG"; check "$?" "no background work left running at exit"
python3 -c 'import json,sys; json.load(open(sys.argv[1]))' \
  "${XDG_CONFIG_HOME}/tv-cpp/channels.json" 2>/dev/null
check "$((! $?))" "channel list still a valid file"

if [[ "$FAIL" != 0 ]]; then
  echo "---- app log (tail) ----" >&2
  tail -40 "$LOG" >&2
  exit 1
fi
say "all checks passed"
