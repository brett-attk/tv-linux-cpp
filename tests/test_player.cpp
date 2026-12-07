#include "infra/background.hpp"
#include "infra/mpv_player.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;

// The player's state handling without a video window (attach() needs an X11
// window and is exercised by scripts/perf_smoke.sh).

TEST_CASE("player clamps volume and tracks mute/OSC before attach", "[player]") {
  tv::MpvPlayer player(true);
  REQUIRE_FALSE(player.ready());
  REQUIRE(player.volume() == 80);
  REQUIRE(player.volume_up(30) == 100);
  REQUIRE(player.volume_down(150) == 0);
  player.set_volume(55);
  REQUIRE(player.volume() == 55);
  REQUIRE(player.mute_toggle());
  REQUIRE(player.muted());
  REQUIRE_FALSE(player.set_mute(false));
  REQUIRE(player.osc_enabled());
  REQUIRE_FALSE(player.set_osc_enabled(false));
  REQUIRE(player.toggle_fullscreen());
  REQUIRE_FALSE(player.toggle_fullscreen());
  player.shutdown();
}

TEST_CASE("player commands before attach are harmless and quick", "[player]") {
  test::LogCapture logs;
  tv::MpvPlayer player;
  const auto started = std::chrono::steady_clock::now();
  player.play("http://192.168.1.27:5004/auto/v2.1");
  player.stop();
  player.play("http://u:p@h/auto/v2.1");
  std::atomic<int> metrics_seen{0};
  std::atomic<bool> metrics_zero{false};
  player.query_metrics([&](tv::MpvPlayer::Metrics m) {  // answered by the worker
    metrics_zero = m.fps == 0.0 && m.drops == 0;
    ++metrics_seen;
  });
  REQUIRE(std::chrono::steady_clock::now() - started < 500ms);
  REQUIRE(test::pump_until([&] { return metrics_seen > 0; }, 1s));
  REQUIRE(metrics_zero);
  REQUIRE(test::pump_until([&] { return logs.contains("before mpv is attached"); }, 1s));
  player.shutdown();
  REQUIRE_FALSE(logs.contains("u:p@"));  // URLs in player logs are redacted
}

TEST_CASE("player shutdown is prompt and idempotent", "[player]") {
  test::LogCapture logs;
  auto player = std::make_unique<tv::MpvPlayer>();
  const auto started = std::chrono::steady_clock::now();
  player->shutdown();
  player->shutdown();
  player->play("http://h/auto/v2.1");  // ignored after shutdown
  player.reset();                      // destructor calls shutdown again
  REQUIRE(std::chrono::steady_clock::now() - started < 500ms);
  REQUIRE(logs.contains("mpv shut down in"));
  REQUIRE_FALSE(tv::bg::unclean_shutdown());
}

// Real playback: an unmapped (invisible) X11 window and mpv's built-in test
// pattern, so no network or media files are needed. Skipped without a display.
#include <X11/Xlib.h>

namespace {

struct HiddenWindow {
  Display* display = nullptr;
  Window window = 0;
  HiddenWindow() {
    display = XOpenDisplay(nullptr);
    if (display) {
      window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 160, 90, 0,
                                   0, 0);
      XFlush(display);
    }
  }
  ~HiddenWindow() {
    if (display) {
      XDestroyWindow(display, window);
      XCloseDisplay(display);
    }
  }
};

}  // namespace

TEST_CASE("player plays a test pattern in a window and shuts down cleanly",
          "[player][x11]") {
  HiddenWindow win;
  if (!win.display) {
    SKIP("no X display");
  }
  test::LogCapture logs;
  std::atomic<int> fullscreen_events{0};
  {
    tv::MpvPlayer player(false);
    player.set_fullscreen_handler([&](bool) { ++fullscreen_events; });
    player.play("av://lavfi:testsrc=size=160x90:rate=10");  // queued before attach
    player.attach(static_cast<int64_t>(win.window));
    REQUIRE(player.ready());
    player.attach(static_cast<int64_t>(win.window));  // second attach is ignored

    // Media queued before attach is not replayed; start it now.
    player.play("av://lavfi:testsrc=size=160x90:rate=10");
    REQUIRE(test::pump_until([&] { return logs.contains("Stream loaded"); }, 5s));

    player.set_volume(30);
    player.set_mute(true);
    player.set_osc_enabled(true);
    player.set_osc_enabled(false);
    player.set_fullscreen(true);
    REQUIRE(test::pump_until([&] { return fullscreen_events > 0; }, 3s));
    player.set_fullscreen(false);
    // Shared: queries still queued may answer after this block's locals die.
    struct Seen {
      std::atomic<bool> fps{false};
      std::atomic<bool> drops_valid{true};
    };
    auto seen = std::make_shared<Seen>();
    REQUIRE(test::pump_until(
        [&] {
          player.query_metrics([seen](tv::MpvPlayer::Metrics m) {
            if (m.fps > 0.0) {
              seen->fps = true;
            }
            if (m.drops < 0) {
              seen->drops_valid = false;
            }
          });
          return seen->fps.load();
        },
        5s));
    REQUIRE(seen->drops_valid);

    player.play("http://127.0.0.1:1/auto/v2.1");  // nothing there: logged, not fatal
    REQUIRE(test::pump_until([&] { return logs.contains("Playback ended with error"); }, 5s));
    REQUIRE_FALSE(logs.contains("ytdl_hook"));  // failed addresses go nowhere else
    player.stop();

    const auto started = std::chrono::steady_clock::now();
    player.shutdown();
    REQUIRE(std::chrono::steady_clock::now() - started < 2s);
  }
  REQUIRE(logs.contains("mpv initialized (vo=x11"));
  REQUIRE(logs.contains("already attached"));
  REQUIRE(logs.contains("mpv shut down in"));
  REQUIRE_FALSE(tv::bg::unclean_shutdown());
}

TEST_CASE("player starts live media at an offset and reports its events",
          "[player][x11][virtual]") {
  HiddenWindow win;
  if (!win.display) {
    SKIP("no X display");
  }
  test::LogCapture logs;
  std::mutex m;
  std::vector<tv::MediaEvent> events;
  auto saw = [&](tv::MediaEvent::Kind kind, int gen) {
    std::lock_guard<std::mutex> lock(m);
    for (const auto& e : events) {
      if (e.kind == kind && e.gen == gen) {
        return true;
      }
    }
    return false;
  };
  test::LocalHttpServer server([](const std::string&) {
    return "HTTP/1.1 404 X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  });
  {
    tv::MpvPlayer player(true);
    player.set_media_handler([&](const tv::MediaEvent& e) {
      std::lock_guard<std::mutex> lock(m);
      events.push_back(e);
    });
    player.attach(static_cast<int64_t>(win.window));

    // Joining 30 s into a 60 s program.
    tv::PlayOptions live;
    live.live = true;
    live.start = 30.0;
    const int gen = player.play("av://lavfi:testsrc=size=160x90:rate=10:duration=60", live);
    REQUIRE(test::pump_until([&] { return saw(tv::MediaEvent::Kind::Loaded, gen); }, 5s));
    std::optional<double> pos;
    std::atomic<bool> answered{false};
    player.query_position([&](std::optional<double> p) {
      pos = p;
      answered = true;
    });
    REQUIRE(test::pump_until([&] { return answered.load(); }, 2s));
    REQUIRE(pos);
    REQUIRE(*pos >= 29.0);
    REQUIRE(*pos < 35.0);
    player.seek_to(58.5);  // allowed for the scheduler itself
    REQUIRE(test::pump_until([&] { return saw(tv::MediaEvent::Kind::Ended, gen); }, 5s));

    // A card keeps its generation while only its text changes.
    const int card = player.show_card("{\\an5}COMING UP NEXT\\NShow");
    REQUIRE(card > gen);
    REQUIRE(player.show_card("{\\an5}COMING UP NEXT\\NShow 0:59") == card);
    REQUIRE(test::pump_until([&] { return saw(tv::MediaEvent::Kind::Loaded, card); }, 5s));

    // Headers go with the media they were given for, and no further.
    tv::PlayOptions with_token;
    with_token.headers = {"Authorization: MediaBrowser Token=\"tok-SECRET\""};
    const int a = player.play(server.base() + "/Videos/x/stream", with_token);
    REQUIRE(test::pump_until([&] { return saw(tv::MediaEvent::Kind::Failed, a); }, 5s));
    const int b = player.play(server.base() + "/other");
    REQUIRE(test::pump_until([&] { return saw(tv::MediaEvent::Kind::Failed, b); }, 5s));
    const auto heads = server.heads();
    REQUIRE(heads.size() >= 2);
    REQUIRE(heads.front().find("Token=\"tok-SECRET\"") != std::string::npos);
    REQUIRE(heads.back().find("/other") != std::string::npos);
    REQUIRE(heads.back().find("tok-SECRET") == std::string::npos);
    player.shutdown();
  }
  REQUIRE_FALSE(logs.contains("mpv command"));  // every command was accepted
  REQUIRE_FALSE(logs.contains("tok-SECRET"));
  REQUIRE(logs.contains("live mode on"));
  REQUIRE(logs.contains("live mode off"));
}

TEST_CASE("player shows a cover beside audio and a panel over it", "[player][x11][music]") {
  HiddenWindow win;
  if (!win.display) {
    SKIP("no X display");
  }
  test::LogCapture logs;
  // A 4x4 grey PPM: the smallest picture mpv's image demuxer reads.
  std::string ppm = "P6\n4 4\n255\n";
  ppm.append(48, '\x80');
  test::LocalHttpServer server([ppm](const std::string& path) {
    if (path.rfind("/cover.ppm", 0) == 0) {
      return "HTTP/1.1 200 OK\r\nContent-Type: image/x-portable-pixmap\r\nContent-Length: " +
             std::to_string(ppm.size()) + "\r\nConnection: close\r\n\r\n" + ppm;
    }
    return std::string("HTTP/1.1 404 X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  });
  std::mutex m;
  std::vector<tv::MediaEvent> events;
  auto loaded = [&](int gen) {
    std::lock_guard<std::mutex> lock(m);
    return std::any_of(events.begin(), events.end(), [&](const tv::MediaEvent& e) {
      return e.kind == tv::MediaEvent::Kind::Loaded && e.gen == gen;
    });
  };
  {
    tv::MpvPlayer player(true);
    player.set_media_handler([&](const tv::MediaEvent& e) {
      std::lock_guard<std::mutex> lock(m);
      events.push_back(e);
    });
    player.attach(static_cast<int64_t>(win.window));

    tv::PlayOptions music;
    music.live = true;
    music.start = 5.0;
    music.cover_url = server.base() + "/cover.ppm?id=al-1&t=tok-SECRET";
    const int gen = player.play("av://lavfi:sine=f=440:duration=30", music);
    player.set_overlay(std::string("{\\an7\\pos(700,140)}NOW PLAYING"));
    REQUIRE(test::pump_until([&] { return loaded(gen); }, 5s));
    REQUIRE(test::pump_until([&] { return server.requests() >= 1; }, 5s));
    REQUIRE(server.paths().front().rfind("/cover.ppm?id=al-1", 0) == 0);
    player.set_overlay(std::nullopt);

    // The next media has no cover: nothing more is fetched.
    const int next = player.play("av://lavfi:sine=f=220:duration=30");
    REQUIRE(test::pump_until([&] { return loaded(next); }, 5s));
    test::pump_for(300ms);
    REQUIRE(server.requests() == 1);
    player.shutdown();
  }
  REQUIRE(logs.contains("cover art"));
  REQUIRE_FALSE(logs.contains("mpv command"));  // the overlay commands were accepted
  REQUIRE_FALSE(logs.contains("tok-SECRET"));
}
