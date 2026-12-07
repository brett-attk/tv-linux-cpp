# Bun-Bun TV App

Simulate cable/broadcast TV from your media servers. Bun-Bun TV turns your
Jellyfin and Navidrome libraries into scheduled channels you tune in to like
real TV and radio, alongside live over-the-air channels from an HDHomeRun
tuner. A GTK 3 + libmpv app for Linux.

**Version:** see [`VERSION`](VERSION) (current: **1.0.0**). Shown in the app under
**Help → About…**, which also links to this repository:
https://github.com/brett-attk/tv-linux-cpp

Licensed under the [MIT License](LICENSE).

## System requirements

- **Operating system:** Linux. The setup steps below are for Debian/Ubuntu;
  other distributions work if they provide the same libraries.
- **Desktop session:** X11, or Wayland with XWayland. The app runs as an
  X11 window (`./run.sh` sets `GDK_BACKEND=x11`) so mpv can draw video
  inside it. Wayland without XWayland shows no picture.
- **Libraries:** GTK 3 (gtkmm 3.0), libmpv, libcurl, nlohmann-json 3.2 or
  newer, and spdlog 1.12 or newer (optional: if it is missing, CMake
  downloads it, which needs internet access during the build).
- **Build tools:** CMake 3.16 or newer, a C++17 compiler (g++ or clang),
  and pkg-config.
- **Sources (at least one):**
  - live TV: an HDHomeRun (or compatible) tuner on your local network;
  - virtual channels: a [Jellyfin](https://jellyfin.org) server;
  - music channels: a [Navidrome](https://www.navidrome.org) server.
- **Optional, for tests:** `xvfb` and `ffmpeg` for the UI and smoke tests,
  and `clang` for the thread-sanitizer build (see [Tests and checks](#tests-and-checks)).

## Features

- Left pane: channel list with friendly names; right-click for Favorite / Edit / Remove
- Channels are listed in titled groups, **Virtual** (at the top), **Music** and
  **Over the Air**; favorites sort first within each group and show a heart icon
- Settings menu, grouped by source: virtual channels and Jellyfin sign-in;
  music channels and Navidrome sign-in; HDHomeRun import and guide/signal
  refresh; adding a channel by address
- Right pane: embedded mpv video
- Channel Prev / Next, volume, mute, fullscreen; an info icon in the playback
  bar shows what's on now and next when you hover over it
- **Virtual channels** from a [Jellyfin](https://jellyfin.org) library: TV-style
  channels that air shows and movies on a schedule (see [Virtual channels](#virtual-channels))
- **Music channels** from a [Navidrome](https://www.navidrome.org) library: radio-style
  channels that play songs on a schedule, with the album cover and station
  breaks (see [Music channels](#music-channels))
- **TV Guide** (View → TV Guide, `G`): a grid of what's on now and later on every channel
- Local-only persistence under XDG paths (see [Where data is stored](#where-data-is-stored))

## Setup and install (Debian/Ubuntu)

Do these steps once, from a terminal.

### 1. Get the code

```bash
git clone https://github.com/brett-attk/tv-linux-cpp.git
cd tv-linux-cpp
```

### 2. Install system packages

```bash
sudo apt update
sudo apt install cmake g++ pkg-config libgtkmm-3.0-dev libmpv-dev \
  libcurl4-openssl-dev nlohmann-json3-dev libspdlog-dev
```

These provide the C++ compiler, GTK 3 UI toolkit, libmpv (video), libcurl
(network), JSON support, and spdlog (logging). If `libspdlog-dev` is not
installed, CMake downloads a pinned spdlog release instead.

### 3. Build the app

From the project directory (`tv-linux-cpp`):

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

This creates the binary at `build/tv-cpp`.

Optional — run the unit tests:

```bash
ctest --test-dir build --output-on-failure
```

### 4. Run the app

```bash
./run.sh
```

`run.sh` starts the app with X11 embedding enabled (needed for video on Wayland).

On first launch the channel list is empty. Add live TV channels from your
tuner under **Settings → Manage Connections…** (HDHomeRun tab), or make
scheduled channels with **Settings → Add Virtual Channel…**.
Your list is saved only on this machine (see [Where data is stored](#where-data-is-stored)).

**Later launches:** from the project directory, run `./run.sh` again
(no reinstall needed).

**Alternative launch** (same as `./run.sh`):

```bash
GDK_BACKEND=x11 ./build/tv-cpp
```

### 5. Optional: install system-wide

Only if you want a Start Menu / app launcher entry and `tv-cpp` on your PATH:

```bash
sudo cmake --install build
```

Install also refreshes the icon/desktop caches. If the launcher still shows an
old (white-backed) icon, log out and back in — shells often keep icons cached
in memory.

Then you can open **Bun-Bun TV App** from your desktop menu, or run:

```bash
GDK_BACKEND=x11 tv-cpp
```

## Where data is stored

Nothing from your channel list is shipped in the git repo. On first launch the
app creates the config directory and empty files as needed.

| What | File | Notes |
|------|------|--------|
| **Channel list + favorites** | `~/.config/tv-cpp/channels.json` | Updated when you add, edit, remove, import, or favorite a channel |
| **App settings** (e.g. OSC on/off) | `~/.config/tv-cpp/settings.json` | Preferences that survive restarts |
| **Jellyfin sign-in** | `~/.config/tv-cpp/jellyfin.json` | Server address, user and access token (owner-only, mode 600). Your password is never stored |
| **Navidrome sign-in** | `~/.config/tv-cpp/navidrome.json` | Server address, user, and a salt and token derived from your password (owner-only, mode 600). Your password is never stored, but the token works like one for this server's music API, so treat the file as private |
| **Virtual and music channels** | `~/.config/tv-cpp/virtual/<id>.json` | Each channel's choices, the items it may play and its schedule: a year for video, three months for music (a few MB; saved about once a day). No credentials |
| **TV guide cache** | `~/.cache/tv-cpp/guide.json` | HDHomeRun listings, so the guide shows without a download |
| **Log** | `~/.local/state/tv-cpp/tv-cpp.log` | Rotating app log (5 × 5 MB); see [Logging](#logging-and-bug-reports) |

```bash
# Inspect your channel list
less ~/.config/tv-cpp/channels.json

# Inspect settings
less ~/.config/tv-cpp/settings.json

# Inspect the log
less ~/.local/state/tv-cpp/tv-cpp.log
```

Older versions wrote `error.log` in the same folder; it is no longer
used and can be deleted.

To relocate storage, set `XDG_CONFIG_HOME`, `XDG_CACHE_HOME` and/or `XDG_STATE_HOME`
before launching.

## Controls

| Action | UI | Keys |
|--------|----|------|
| Play / Stop | Play icon on selected row | — |
| About | Settings → About | — |
| Favorite / Edit / Remove | Right-click channel | — |
| Set up HDHomeRun, Jellyfin, Navidrome | Settings → Manage Connections… | — |
| Refresh TV guide and signal levels | Settings → Refresh Guide and Signal Data | — |
| What's playing | Hover the ⓘ icon in the playback bar | — |
| Previous / next | Prev / Next | Page Up / Page Down |
| Volume (level in the buttons' tooltip) | Vol − / Vol + | `-` / `+` |
| Mute | Mute | `m` |
| OSC | OSC toggle | — |
| Fullscreen | Fullscreen | `f` / Esc to exit |
| Subtitles (off at start) | — | `j` cycles tracks, `v` shows/hides |
| TV Guide | View → TV Guide | `g` (in the guide: arrows, Page Up/Down for days, Enter tunes, Esc closes) |
| New virtual or music channel | Settings → Add Virtual Channel… | — |
| Replan a virtual or music channel | Right-click → Rebuild Schedule | — |

### Manage Connections

**Settings → Manage Connections…** sets up all three sources in one window,
with a tab each for **HDHomeRun**, **Jellyfin** and **Navidrome**. Every tab
works the same way: the top line says what is connected now, the network is
scanned the first time the tab is shown (**Scan** searches again), and
connections already in use are listed first, marked **(in use)**. Picking a
server fills in its address; you can also type one. Changes apply at once,
so set up as many as you like, then **Close**. Come back any time to sign in
again, sign out, add more channels or change the guide setting.

### Add Virtual Channel

**Settings → Add Virtual Channel…** makes both kinds of scheduled channel.
Its first step asks for the type: **Video channel** (shows and movies from
Jellyfin) or **Music channel** (songs from Navidrome), each with the mark the
channel list uses for it. A type can only be picked once its server is set
up; until then it is greyed out with a **Manage Connections…** button, and
it becomes available as soon as you sign in there.

### HDHomeRun import

1. Open **Settings → Manage Connections…** (HDHomeRun tab)
2. Pick the tuner found on your network, or enter its address (examples: `192.168.1.27`, `http://hdhomerun.local`, or `http://192.168.1.27/lineup.json`)
3. Click **Fetch lineup** to load its channels
4. Check the channels to add, then **Add selected**

Channels already in your list (same stream URL) are marked and skipped.

The TV guide for a tuner's channels is opt-in: turn on **Share this tuner's
device ID to get the TV guide** (the ⓘ button explains why). It sends the
tuner's guide code to SiliconDust's guide service; without it, live TV and
signal levels still work but there are no listings. To change it later,
fetch the tuner's lineup again, flip the switch and click **Save**.

### Virtual channels

A virtual channel plays shows and movies from your Jellyfin server on a
schedule, like a broadcast station. Tuning in joins whatever is on at that
moment, partway through if it already started. Like real TV, it can't be
paused, rewound or skipped (the row shows a TV icon, and the playback bar
shows **LIVE**).

1. **Settings → Manage Connections…** (Jellyfin tab): pick the server found
   on your network (or type its address, e.g. `192.168.1.40:8096`) and sign
   in.
2. **Settings → Add Virtual Channel…**: pick **Video channel** (the TV mark
   the channel list shows), then choose what to air (TV shows, movies, a
   movie genre, or a collection/playlist), tick the ones you want, then
   name the channel and choose the order:
   - **Sequential**: episodes in order, shows taking turns.
   - **Shuffle**: a random mix that stays the same once planned.
3. Check the preview and click **Create**.

Specials (season 0) and episodes Jellyfin lists without a file are left out.
Subtitles start off; press `j` to turn them on.

Every program is followed by a short break (5 minutes by default; 0–30 can be
set) showing a **Coming up next** card over no-signal static. Schedules are
planned a year ahead, kept in `~/.config/tv-cpp/virtual/`, and topped up
daily. About once a day the app checks Jellyfin for new or removed episodes;
if anything changed, the coming week stays as planned and everything after
it is replanned. **Rebuild Schedule** checks immediately and replans
everything after the current program. **Edit…** on the channel reopens the
wizard.

If the server can't be reached, the channel shows an "Off the air" card
until it can; a program that is gone from the library shows "Please stand
by" until the next one. Watching never changes your watched state or resume
positions in Jellyfin.

### Music channels

A music channel plays songs from your Navidrome server on a schedule, like a
radio station: tuning in joins the song that is on, partway through. It
can't be paused or skipped. The row shows headphones and sits in the
**Music** group. While a song plays, its album cover fills the left of the
picture and a panel on the right shows the title, artist and album, a
progress bar, and the next three songs.

1. **Settings → Manage Connections…** (Navidrome tab): pick the server found
   on your network
   (or type its address, e.g. `192.168.1.40:4533`, or the address you open
   Navidrome at in a browser) and sign in. Navidrome doesn't announce
   itself, so the app looks for its default port, 4533, on your local
   network (your own subnet, at most 254 addresses) and asks anything that
   answers whether it is a Navidrome server, without sending credentials.
   A server behind a different port or a reverse proxy has to be typed in.
2. **Settings → Add Virtual Channel…**: pick **Music channel** (the
   headphones mark), then choose playlists, artists, albums or genres, tick
   the ones you want, then name the channel and choose:
   - **Sequential**: songs in the order listed (playlist order; albums track
     by track; an artist's albums oldest first). **Shuffle**: a random mix
     that stays the same once planned.
   - **Station break every** 30 minutes of music (5–180), **lasting** 2
     minutes (0 for none). A break shows the channel's name and the next
     song over no-signal static.
3. Check the preview and click **Create**.

Schedules are planned three months ahead and topped up daily; new or removed
songs are picked up the same way as for virtual channels. Navidrome is
asked for each song's original file (no transcoding), so tuning in can start
partway through it. Sign-in uses the Subsonic API's token method: the app
keeps a random salt and `md5(password + salt)`, never the password. Like the
media URLs, these go in each request's address, and the log masks every
address's query values. Signing out deletes them.

## Project layout

```
src/
  main.cpp              entry (logging setup + GDK_BACKEND)
  app.*                 Gtk::Application (quits cleanly on Ctrl-C / SIGTERM)
  presenter/            MainPresenter (MVP coordinator); guide, signal and
                        virtual-channel controllers; the break-card layout
  model/                channels, settings, HDHomeRun, Jellyfin and Navidrome
                        clients, media providers, virtual-channel schedules
                        (no GTK)
  view/                 gtkmm widgets and dialogs (channel list, TV guide,
                        Manage Connections, Add Virtual Channel wizard)
  infra/                paths, logging, mpv player, theme, icons
data/                   application icon and desktop entry
tests/                  unit tests (no display required)
tests/ui/               UI tests: the real windows on a virtual display (Xvfb)
scripts/                check_all, sanitizers, coverage, perf and app smoke tests
```

## Tests and checks

`ctest --test-dir build` runs the unit tests, and, when `xvfb` and `ffmpeg`
are installed, the UI tests (the real windows on a virtual display) and an
app smoke test (plays a local test stream, then quits cleanly). Without them
those are skipped, not failed.

```bash
sudo apt install ffmpeg xvfb clang   # once: UI tests, smoke tests, TSan
./scripts/check_all.sh --quick       # warnings-as-errors build, all tests, perf
./scripts/check_all.sh               # also sanitizers and coverage floors
```

The performance smoke test (`./scripts/perf_smoke.sh`, or
`cmake --build build --target perf-smoke`) checks launch time, memory (RSS),
playback FPS and that the UI thread never stalls more than 50 ms while video
plays. See [CONTRIBUTING.md](CONTRIBUTING.md) for thresholds and override env
vars.

## Troubleshooting

| Problem | What to check |
|---------|----------------|
| `cmake` or package not found | Re-run step 2 (install system packages) |
| Build errors about gtkmm / mpv / curl / json | Same — install the packages in step 2, then rebuild (step 3) |
| Black video / no picture | Launch with `./run.sh` (forces X11). Plain Wayland without X11 embedding will not work |
| Connection / network errors | Details are written to `~/.local/state/tv-cpp/tv-cpp.log`; rerun with `TV_CPP_LOG=debug,net=trace` for request-level detail |
| Playback problems | Rerun with `TV_CPP_LOG=debug,libmpv=debug` to capture mpv's own output |
| Virtual channel shows "Sign in to Jellyfin" | **Settings → Manage Connections…** (Jellyfin tab); the saved sign-in was rejected or removed |
| Virtual channel shows "Off the air" or the wrong program | Rerun with `TV_CPP_LOG=info,virtual=debug,jellyfin=debug`; the log shows what was scheduled, when it was tuned and any drift corrections |
| Wizard lists are empty or wrong | Same log settings plus `ui=debug`; each library listing is logged with its size and time |
| A type is greyed out in Add Virtual Channel, or Scan finds nothing | Rerun with `TV_CPP_LOG=info,ui=debug`; the log shows which types have a connection, each Manage Connections tab opened, and what every scan found |
| Navidrome server not found by Scan | It must listen on port 4533 on your local subnet; otherwise type its address. `TV_CPP_LOG=info,navidrome=debug` logs what the scan found |
| Music channel shows "Sign in to Navidrome" | **Settings → Manage Connections…** (Navidrome tab); the saved sign-in was rejected or removed. Accounts that sign in through LDAP can't use the token method |
| Music plays but no cover shows | Rerun with `TV_CPP_LOG=info,virtual=debug,navidrome=debug,libmpv=debug`; the album may have no cover art in Navidrome |

```bash
# View the log
less ~/.local/state/tv-cpp/tv-cpp.log
```

## Logging and bug reports

The app logs to `~/.local/state/tv-cpp/tv-cpp.log` (rotated at 5 MB, five
files kept: `tv-cpp.1.log` … `tv-cpp.5.log`). The default level is `info`.
When an error is logged, the most recent debug lines that were hidden at the
current level are written just before it, so even a default-level log shows
what led up to a failure.

Choose the level with the `TV_CPP_LOG` environment variable or `--log-level`
(the command line wins). Both take a global level and optional per-component
overrides:

```bash
TV_CPP_LOG=debug ./run.sh                     # everything at debug
./run.sh --log-level=info,mpv=trace           # trace only the mpv wrapper
./run.sh -v                                   # debug, and echo to the terminal
TV_CPP_LOG=info,libmpv=debug,net=trace ./run.sh
```

Levels: `trace`, `debug`, `info`, `warn`, `error`, `critical`, `off`.
Components: `app`, `ui` (including TV Guide timings), `presenter`, `mpv` (our player wrapper), `libmpv`
(mpv's own messages), `hdhr`, `jellyfin`, `navidrome`, `virtual` (virtual and
music channels and their schedules), `net` (HTTP; `trace` adds curl's headers),
`store`, `settings`, `theme`, `perf`, `gtk` (GLib/GTK warnings).

Log lines are also printed to stderr when it is a terminal, or whenever
`TV_CPP_LOG` or `-v` is set.

**Reporting a bug:** reproduce the problem with `TV_CPP_LOG=debug`
(add `libmpv=debug` for playback issues), then attach `tv-cpp.log`. The log
contains stream and device URLs from your network; remove anything you do not
want to share.

## License

[MIT](LICENSE)
