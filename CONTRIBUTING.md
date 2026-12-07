# Contributing

## Development setup

Follow [Setup and install](README.md#setup-and-install-debianubuntu) in the README to install
dependencies and build.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
./run.sh
```

## Code layout

- **Model** (`src/model/`, library `tv_core`): persistence, HDHomeRun,
  Jellyfin and Navidrome clients, media providers, virtual-channel
  scheduling — no GTK, fully unit-tested
- **Controllers** (`src/presenter/*_controller.*`, `virtual_card.*`, library
  `tv_async`): timers and background work on GLib (guide, signal, virtual
  channels); no widgets, testable with fakes through their `Deps` struct
- **View** (`src/view/`): gtkmm widgets; emit callbacks only
- **Presenter** (`src/presenter/main_presenter.*`): wires store, UI, controllers and player
- Views, presenter and app start-up form the library `tv_ui`; `tv-cpp` is
  just `main.cpp` on top of it, so the UI tests drive the same code
- **Infra** (`src/infra/`): paths, logging (`log.hpp`), libmpv wrapper (`tv_player`),
  background work (`background.hpp`), icons, theme

### The UI thread

The GTK main loop only runs the UI and tells the player what to do; video
and audio play on mpv's own threads. Never block it:

- Network requests, file reads and other slow work go through `bg::run()`,
  with the result handed back by `bg::post(life, ...)` (dropped if the owner
  is gone).
- Every file save goes through an `OrderedWriter` (`infra/ordered_writer.hpp`):
  saves run on workers, one at a time, and the newest queued save of a file
  wins, so an older save never overwrites a newer one or undoes a delete. The
  channel list, settings, sign-ins, virtual channels and the guide cache all
  save this way; failures come back to the UI thread.
- Virtual schedules are planned on workers from a snapshot
  (`plan_snapshot` / `apply_plan`); a plan overtaken by a newer one is dropped.
- Delayed UI callbacks use `bg::after(life, delay, fn)`, never a bare
  `Glib::signal_timeout()` capturing `this`.
- mpv calls (including position queries) go through `MpvPlayer`'s worker.

The UI watchdog logs `UI thread unresponsive for N ms`; `perf_smoke.sh` and
`app_smoke.sh` fail when the worst hitch during playback exceeds 50 ms.

### Media providers

Virtual (video) and music channels share one engine: the schedule
(`model/virtual_channel.*`), the tuner (`VirtualController`) and the wizard
(`view/virtual_wizard.*`). What differs per server lives behind
`MediaProvider` (`model/media_provider.hpp`): which kinds of source it offers,
listing the library, resolving a channel's items, the stream (and cover) URL
of an item, and why an item failed to play. `JellyfinProvider` and
`NavidromeProvider` implement it; each is an immutable snapshot of one
sign-in, replaced through `VirtualController::set_provider()` after signing
in or out, so it is safe to use from worker threads. A channel's
`VirtualChannelDef::provider` picks its provider; its URL scheme
(`tvcpp-virtual:` or `tvcpp-music:`) picks its group in the channel list.
To add a server, implement the interface, add a `Provider` value and wire
its sign-in in `MainPresenter`. Controller tests inject fake providers.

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

```bash
scripts/check_all.sh --quick   # build (warnings are errors), every test, perf
scripts/check_all.sh           # also sanitizers, coverage floors and a Release build
```

- **Unit tests** (`tests/*.cpp`, `tv_core_tests`): model and infra behaviour,
  and controllers with a fake clock and player through their `Deps`.
- **UI tests** (`tests/ui/`, `tv_ui_tests`): the real gtkmm windows on a
  virtual X display (`xvfb-run`; skipped without it). They find widgets by
  what a person sees (button text, field labels) through `ui_support.hpp`, and
  cover Manage Connections, the Add Virtual Channel wizard, the channel list,
  playback bar and TV guide, plus whole-app journeys through `MainWindow` on a
  temporary profile. Network access is replaced through `ConnectionHooks`.
  Add one for any new window, dialog or flow.
- **App smoke** (`scripts/app_smoke.sh`, ctest `app_smoke`): the real binary
  plays a synthetic stream, quits on SIGTERM with status 0 and logs no errors.
- **Logging guard** (ctest `logging_guard`): no `std::cout` / `printf`.

Gates:

- Warnings: `-DTV_CPP_WERROR=ON` turns the project's warnings
  (`-Wall -Wextra -Wpedantic -Wshadow` and more) into errors.
- Sanitizers: `scripts/sanitize.sh [asan|tsan|all]` builds `build-asan/` and
  `build-tsan/` (TSan with clang) and fails on any report. Suppressions in
  `scripts/sanitizers/` cover system and media libraries only.
- Coverage: `scripts/coverage.sh --min 80 --min-core 85 --min-ui 75`.
- Release build: the full run also builds `build-release/` as Release with
  warnings as errors and runs every test there. Optimised builds raise
  warnings a Debug build does not (for example `-Wnull-dereference`).
- Test waits stretch with `TV_CPP_TEST_TIME_SCALE` (the sanitizer runs set it).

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

Measures cold launch time, RSS (idle + playback), mean mpv FPS and the UI
thread's worst hitch under Xvfb with a synthetic local MPEG-TS stream
(ffmpeg). Not part of default `ctest` (`check_all.sh` runs it).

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
`PERF_MAX_DROP_DELTA`, `PERF_MAX_STALL_MS`, `PERF_MAX_LATE_BEATS`,
`PERF_SAMPLE_SECS`.

## Pull requests

1. Keep commits focused and messages imperative (“Add…”, “Fix…”)
2. Ensure `scripts/check_all.sh --quick` passes (the full run for changes
   to threading, saving or start-up)
3. Do not commit `build/`, IDE files, or local config under `~/.config/tv-cpp/`

## Making a release

Before creating a GitHub release:

1. Run the full `scripts/check_all.sh` (not `--quick`) on the commit to be
   released. It must include a passing **release build** step: a Release
   build with warnings as errors and every test run against it. Do not
   release if any step fails.
2. Update [`VERSION`](VERSION) and commit it.
3. Tag the commit (`git tag v<version>`), push the tag, and create the
   GitHub release from it.
