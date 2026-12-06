#include "infra/background.hpp"
#include "infra/mpv_player.hpp"
#include "test_support.hpp"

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
  REQUIRE(player.estimated_fps() == 0.0);    // answered by the worker
  REQUIRE(player.frame_drop_count() == 0);
  REQUIRE(std::chrono::steady_clock::now() - started < 500ms);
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
    REQUIRE(test::pump_until([&] { return player.estimated_fps() > 0.0; }, 5s));
    REQUIRE(player.frame_drop_count() >= 0);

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
