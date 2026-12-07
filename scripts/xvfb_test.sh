#!/usr/bin/env bash
# Runs a UI test on its own virtual X display. Used by ctest for tv_ui_tests;
# without xvfb-run the test sees no display and skips itself (exit 77).
set -euo pipefail
if command -v xvfb-run >/dev/null 2>&1; then
  exec xvfb-run -a -s "-screen 0 1280x1024x24 -nolisten tcp" "$@"
fi
unset DISPLAY WAYLAND_DISPLAY
exec "$@"
