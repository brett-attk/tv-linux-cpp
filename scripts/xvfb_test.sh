#!/usr/bin/env bash
# Runs a UI test on its own virtual X display. Used by ctest for tv_ui_tests;
# without xvfb-run the test sees no display and skips itself (exit 77).
# A private session bus keeps the test away from the user's desktop session
# and from any tv-cpp running there.
set -euo pipefail
BUS=()
command -v dbus-run-session >/dev/null 2>&1 && BUS=(dbus-run-session --)
if command -v xvfb-run >/dev/null 2>&1; then
  exec "${BUS[@]}" xvfb-run -a -s "-screen 0 1280x1024x24 -nolisten tcp" "$@"
fi
unset DISPLAY WAYLAND_DISPLAY
exec "${BUS[@]}" "$@"
