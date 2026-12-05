# Contributing

## Development setup

Follow the [Quick start](README.md#quick-start) in the README to install
dependencies and build.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./run.sh
```

## Code layout

- **Model** (`src/model/`): persistence, HDHomeRun client — no GTK
- **View** (`src/view/`): gtkmm widgets; emit callbacks only
- **Presenter** (`src/presenter/`): wires store, UI, and player
- **Infra** (`src/infra/`): paths, logging (`log.hpp`), libmpv wrapper, icons, theme

Prefer matching existing style: C++17, focused changes, no drive-by refactors.

## Logging

Use the macros in `src/infra/log.hpp`; never write to `std::cout`/`std::cerr`
or `printf` (a ctest check, `logging_guard`, enforces this):

```cpp
#include "infra/log.hpp"

TV_LOG_INFO(log::kHdhr, "Fetched {} channel(s) from {}", channels.size(), url);
TV_LOG_ERROR(log::kStore, "Failed to save channels: {}", log::describe(exc));
```

- Arguments use fmt `{}` formatting and are only formatted when the line is
  kept. Pass `std::string`, not `fs::path` (use `.string()`) or
  `Glib::ustring` (use `.raw()`).
- Pick a component constant from `log.hpp` (add one if a new area appears).
- Use `log::describe(exc)` for exceptions; it adds the exception type.
- Name long-lived threads with `log::set_thread_name("...")` (max 15 chars).
- Never log credentials or full response bodies.

| Level | Use for |
|-------|---------|
| `error` / `critical` | A failure the user sees, or lost data |
| `warn` | Something unexpected that the app recovered from |
| `info` | Lifecycle milestones and user actions (startup, import, channel change) |
| `debug` | State changes and decisions useful when diagnosing a problem |
| `trace` | Per-event detail and network traffic |

Debug lines are kept in a 256-line in-memory backtrace even at `info` and
written out before the next error, so prefer adding `debug` context over
promoting lines to `info`.

## Tests

Add or extend headless tests under `tests/` for model/infra behavior
(URL normalization, channel store, settings). UI and mpv do not need unit tests
for routine changes.

## Static analysis

```bash
# cppcheck (warnings that indicate real bugs)
cppcheck --enable=warning,style,performance,portability --std=c++17 \
  --inline-suppr --suppress=missingIncludeSystem --suppress=unusedFunction \
  --suppress=useStlAlgorithm -I src src

# Optional: clang-tidy (requires compile_commands.json from CMake)
cmake -B build -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
run-clang-tidy -p build 'src/.*\.cpp'
```

## Performance smoke

Measures cold launch time, RSS (idle + playback), and mean mpv FPS under Xvfb
with a synthetic local MPEG-TS stream (ffmpeg). Not part of default `ctest`.

Dependencies: `ffmpeg`, `xvfb` (plus a Release/Debug build of `tv-cpp`).

```bash
sudo apt install ffmpeg xvfb   # once
cmake --build build -j
./scripts/perf_smoke.sh
# or
cmake --build build --target perf-smoke
```

Override thresholds with env vars if needed: `PERF_MAX_LAUNCH_MS`,
`PERF_MAX_IDLE_RSS_KB`, `PERF_MAX_PLAY_RSS_KB`, `PERF_MIN_MEAN_FPS`,
`PERF_MAX_DROP_DELTA`, `PERF_SAMPLE_SECS`.

## Pull requests

1. Keep commits focused and messages imperative (“Add…”, “Fix…”)
2. Ensure `cmake --build build` and `ctest --test-dir build` pass
3. Do not commit `build/`, IDE files, or local config under `~/.config/tv-cpp/`
