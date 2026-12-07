#include "presenter/guide_controller.hpp"
#include "presenter/signal_controller.hpp"
#include "test_support.hpp"

#include <atomic>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;
using tv::Channel;
using tv::GuideController;
using tv::GuideProgram;
using tv::SignalColor;
using tv::SignalController;

namespace {

constexpr const char* kDevice = "http://192.168.1.27";
constexpr std::int64_t kHour = 3600;
constexpr std::int64_t kNow = 1'800'000'000;  // fixed "current time"

Channel hdhr(const std::string& id, const std::string& number) {
  return {number + "  CH", "http://192.168.1.27:5004/auto/v" + number, id, false};
}

Channel manual(const std::string& id) {
  return {"Web", "https://cdn.example/live.m3u8", id, false};
}

GuideProgram prog(std::int64_t start, std::int64_t end, const std::string& title) {
  GuideProgram p;
  p.start = start;
  p.end = end;
  p.title = title;
  return p;
}

/** Listings for 2.1 and 4.1 covering [kNow - 1h, kNow + hours). */
tv::GuideByNumber listings(const std::string& title, std::int64_t hours = 4) {
  tv::GuideByNumber guide;
  guide["2.1"] = {prog(kNow - kHour, kNow + hours * kHour, title)};
  guide["4.1"] = {prog(kNow - kHour, kNow + hours * kHour, title + " 4")};
  return guide;
}

/** Records what the controller shows. */
struct GuideScreen {
  std::map<std::string, std::string> lines;
  std::string playing;
  int updates = 0;
};

struct GuideHarness {
  test::TempDir dir{"tv-cpp-test-guide-ctl"};
  GuideScreen screen;
  std::atomic<int> fetches{0};
  std::int64_t now = kNow;
  std::function<tv::GuideByNumber(const std::string&)> fetch = [](const std::string&) {
    return listings("Fresh");
  };

  GuideController::Deps deps() {
    GuideController::Deps d;
    d.show_channel = [this](const std::string& id, const std::string& line,
                            const std::string&) {
      screen.lines[id] = line;
      ++screen.updates;
    };
    d.show_playing = [this](const std::string& details) { screen.playing = details; };
    d.fetch = [this](const std::string& device) {
      ++fetches;
      return fetch(device);
    };
    d.cache_file = dir.path() / "guide.json";
    d.clock = [this] { return now; };
    d.tick = 20ms;
    return d;
  }
};

}  // namespace

TEST_CASE("guide uses saved listings that still cover now", "[controller][guide]") {
  test::LogCapture logs;
  GuideHarness h;
  tv::save_guide_cache(h.dir.path() / "guide.json", {{kDevice, listings("Cached")}});

  GuideController guide(h.deps(), true);
  guide.set_channels({hdhr("a", "2.1"), hdhr("b", "4.1"), manual("c")});
  // The saved listings are read in the background, then shown...
  REQUIRE(test::pump_until([&] { return h.screen.lines["a"].rfind("Cached · until ", 0) == 0; }));
  test::pump_for(80ms);  // ...and several ticks later nothing was downloaded

  REQUIRE(h.fetches == 0);
  REQUIRE(h.screen.lines["b"].rfind("Cached 4 · until ", 0) == 0);
  REQUIRE(h.screen.lines["c"].empty());  // not an HDHomeRun channel
  REQUIRE(logs.contains("Loaded saved TV guide for 1 device(s)"));
}

TEST_CASE("guide downloads when saved listings no longer cover now", "[controller][guide]") {
  GuideHarness h;
  // Saved listings end within the refresh margin: stale.
  tv::GuideByNumber old;
  old["2.1"] = {prog(kNow - kHour, kNow + 10 * 60, "Old")};
  tv::save_guide_cache(h.dir.path() / "guide.json", {{kDevice, old}});

  GuideController guide(h.deps(), true);
  guide.set_channels({hdhr("a", "2.1")});
  REQUIRE(test::pump_until([&] { return h.screen.lines["a"].rfind("Fresh", 0) == 0; }));
  REQUIRE(h.fetches == 1);

  // The new listings were written back to the cache (in the background).
  REQUIRE(tv::bg::wait_for_idle(test::scaled(2s)));
  const auto saved = tv::load_guide_cache(h.dir.path() / "guide.json");
  REQUIRE(saved.at(kDevice).at("2.1").front().title == "Fresh");

  // Covered now: further ticks do not download again.
  test::pump_for(80ms);
  REQUIRE(h.fetches == 1);
}

TEST_CASE("guide never downloads for a device without consent", "[controller][guide]") {
  test::LogCapture logs;
  GuideHarness h;
  bool agreed = false;
  auto deps = h.deps();
  deps.may_share_device = [&](const std::string& device) {
    return agreed && device == kDevice;
  };
  GuideController guide(std::move(deps), true);
  guide.set_channels({hdhr("a", "2.1")});
  test::pump_for(80ms);  // several ticks
  guide.refresh_now();   // a forced refresh is no exception
  test::pump_for(40ms);
  REQUIRE(h.fetches == 0);
  REQUIRE(h.screen.lines["a"].empty());
  REQUIRE(logs.contains("sharing its device ID was not allowed"));

  agreed = true;
  guide.consent_changed();
  REQUIRE(test::pump_until([&] { return h.screen.lines["a"].rfind("Fresh", 0) == 0; }));
  REQUIRE(h.fetches == 1);
}

TEST_CASE("guide download failures wait before retrying", "[controller][guide]") {
  test::LogCapture logs;
  GuideHarness h;
  h.fetch = [](const std::string&) -> tv::GuideByNumber {
    throw tv::HdhrError("offline", true);
  };
  GuideController::Deps deps = h.deps();
  deps.retry_seconds = 600;
  GuideController guide(std::move(deps), true);
  guide.set_channels({hdhr("a", "2.1")});
  REQUIRE(test::pump_until([&] { return !guide.fetching() && h.fetches == 1; }));
  test::pump_for(80ms);
  REQUIRE(h.fetches == 1);  // within the retry wait
  REQUIRE(logs.contains("Could not load TV guide for http://192.168.1.27: offline"));

  h.now += 601;  // retry wait over
  REQUIRE(test::pump_until([&] { return h.fetches == 2; }));
}

TEST_CASE("guide refresh_now downloads even when listings are current", "[controller][guide]") {
  GuideHarness h;
  tv::save_guide_cache(h.dir.path() / "guide.json", {{kDevice, listings("Cached")}});
  GuideController guide(h.deps(), true);
  guide.set_channels({hdhr("a", "2.1")});
  REQUIRE(h.fetches == 0);
  guide.refresh_now();
  REQUIRE(test::pump_until([&] { return h.screen.lines["a"].rfind("Fresh", 0) == 0; }));
  REQUIRE(h.fetches == 1);
}

TEST_CASE("guide queues a requested refresh during a download", "[controller][guide]") {
  GuideHarness h;
  std::promise<void> release;
  auto gate = release.get_future().share();
  h.fetch = [gate](const std::string&) {
    gate.wait();
    return listings("Fresh");
  };
  GuideController guide(h.deps(), true);
  guide.set_channels({hdhr("a", "2.1")});  // download #1 (blocked), once the cache is read
  REQUIRE(test::pump_until([&] { return h.fetches == 1; }));
  REQUIRE(guide.fetching());
  guide.refresh_now();                      // queued, not a second thread
  test::pump_for(30ms);
  REQUIRE(h.fetches == 1);
  release.set_value();
  REQUIRE(test::pump_until([&] { return h.fetches == 2 && !guide.fetching(); }));
}

TEST_CASE("guide shows the playing channel's show", "[controller][guide]") {
  GuideHarness h;
  tv::save_guide_cache(h.dir.path() / "guide.json", {{kDevice, listings("Cached")}});
  GuideController guide(h.deps(), true);
  guide.set_channels({hdhr("a", "2.1")});
  guide.set_playing(hdhr("a", "2.1"));
  // The saved listings are read in the background, then shown.
  REQUIRE(test::pump_until([&] { return h.screen.playing.rfind("Now: Cached (", 0) == 0; }));
  guide.set_playing(std::nullopt);
  REQUIRE(h.screen.playing.empty());
}

TEST_CASE("disabled guide never downloads or loads the cache", "[controller][guide]") {
  test::LogCapture logs;
  GuideHarness h;
  tv::save_guide_cache(h.dir.path() / "guide.json", {{kDevice, listings("Cached")}});
  GuideController guide(h.deps(), false);
  guide.set_channels({hdhr("a", "2.1")});
  guide.refresh_now();
  test::pump_for(60ms);
  REQUIRE(h.fetches == 0);
  REQUIRE(h.screen.lines["a"].empty());
  REQUIRE(logs.contains("TV guide disabled in settings"));
  REQUIRE(logs.contains("not refreshing"));
}

TEST_CASE("guide results arriving after destruction are dropped", "[controller][guide]") {
  GuideHarness h;
  std::promise<void> release;
  auto gate = release.get_future().share();
  h.fetch = [gate](const std::string&) {
    gate.wait();
    return listings("Late");
  };
  {
    GuideController guide(h.deps(), true);
    guide.set_channels({hdhr("a", "2.1")});
    REQUIRE(guide.fetching());
  }  // destroyed while the download is still running: must not block
  const int updates = h.screen.updates;
  release.set_value();
  REQUIRE(tv::bg::wait_for_idle(test::scaled(2s)));
  test::pump_for(50ms);
  REQUIRE(h.screen.updates == updates);  // nothing touched the gone controller
}

namespace {

struct Dot {
  std::optional<SignalColor> color;
  std::string tooltip;
  bool live = false;
};

struct SignalHarness {
  std::map<std::string, Dot> dots;
  std::mutex mutex;
  std::atomic<int> scans{0};
  std::atomic<int> polls{0};
  std::atomic<bool> scan_fails{false};
  tv::SignalByNumber live_levels = {{"2.1", {100, 100, true}}};

  SignalController::Deps deps() {
    SignalController::Deps d;
    d.show = [this](const std::string& id, std::optional<SignalColor> color,
                    const std::string& tooltip, bool live) {
      dots[id] = {color, tooltip, live};
    };
    d.fetch_scan = [this](const std::string&) -> tv::SignalByNumber {
      ++scans;
      if (scan_fails) {
        throw tv::HdhrError("unreachable", true);
      }
      return {{"2.1", {95, 92, false}}, {"4.1", {85, 75, false}}, {"5.1", {60, 40, false}}};
    };
    d.fetch_live = [this](const std::string&) {
      ++polls;
      std::lock_guard<std::mutex> lock(mutex);
      return live_levels;
    };
    d.scan_refresh = 10s;
    d.scan_retry = 10s;
    d.live_poll = 20ms;
    return d;
  }
};

}  // namespace

TEST_CASE("signal dots follow scan levels", "[controller][signal]") {
  SignalHarness h;
  SignalController signal(h.deps());
  signal.set_channels(
      {hdhr("a", "2.1"), hdhr("b", "4.1"), hdhr("c", "5.1"), hdhr("d", "7.1"), manual("e")});
  // Before the first scan answers, HDHomeRun channels show nothing.
  REQUIRE_FALSE(h.dots["a"].color);
  REQUIRE(test::pump_until([&] { return !signal.scanning(); }));

  REQUIRE(h.dots["a"].color == SignalColor::Good);
  REQUIRE(h.dots["b"].color == SignalColor::Mid);
  REQUIRE(h.dots["c"].color == SignalColor::Bad);
  REQUIRE(h.dots["d"].color == SignalColor::Bad);  // no status for 7.1
  REQUIRE(h.dots["d"].tooltip == tv::no_signal_tooltip());
  REQUIRE_FALSE(h.dots["e"].color);                 // not an HDHomeRun channel
  REQUIRE(h.dots["a"].tooltip == "Signal 95% · Quality 92% (last scan)");
  REQUIRE_FALSE(h.dots["a"].live);
  REQUIRE(h.scans == 1);
}

TEST_CASE("unreachable device shows no signal", "[controller][signal]") {
  test::LogCapture logs;
  SignalHarness h;
  h.scan_fails = true;
  SignalController signal(h.deps());
  signal.set_channels({hdhr("a", "2.1")});
  REQUIRE(test::pump_until([&] { return !signal.scanning(); }));
  REQUIRE(h.dots["a"].color == SignalColor::Bad);
  REQUIRE(logs.contains("Could not read signal levels from http://192.168.1.27: unreachable"));
}

TEST_CASE("playing channel gets live levels until playback stops", "[controller][signal]") {
  SignalHarness h;
  SignalController signal(h.deps());
  signal.set_channels({hdhr("a", "2.1"), hdhr("b", "4.1")});
  REQUIRE(test::pump_until([&] { return !signal.scanning(); }));

  signal.set_playing(hdhr("a", "2.1"));
  REQUIRE(signal.live_polling());
  REQUIRE(test::pump_until([&] { return h.dots["a"].live; }));
  REQUIRE(h.dots["a"].tooltip == "Signal 100% · Quality 100% (live)");
  REQUIRE(test::pump_until([&] { return h.polls >= 3; }));  // keeps polling

  {  // the live level drops
    std::lock_guard<std::mutex> lock(h.mutex);
    h.live_levels = {{"2.1", {100, 60, true}}};
  }
  REQUIRE(test::pump_until([&] { return h.dots["a"].color == SignalColor::Bad; }));

  signal.set_playing(std::nullopt);
  REQUIRE_FALSE(signal.live_polling());
  REQUIRE_FALSE(h.dots["a"].live);  // back to the scan level
  REQUIRE(h.dots["a"].color == SignalColor::Good);
  const int polls = h.polls;
  test::pump_for(80ms);
  REQUIRE(h.polls <= polls + 1);  // at most one in flight when stopped

  signal.set_playing(manual("x"));  // not HDHomeRun: nothing to poll
  REQUIRE_FALSE(signal.live_polling());
}

TEST_CASE("signal refresh_now rescans", "[controller][signal]") {
  SignalHarness h;
  SignalController signal(h.deps());
  signal.set_channels({hdhr("a", "2.1")});
  REQUIRE(test::pump_until([&] { return !signal.scanning(); }));
  signal.refresh_now();
  signal.refresh_now();  // queued behind the running scan
  REQUIRE(test::pump_until([&] { return h.scans == 3 && !signal.scanning(); }));
}

TEST_CASE("signal controller can be destroyed with work in flight", "[controller][signal]") {
  SignalHarness h;
  std::promise<void> release;
  auto gate = release.get_future().share();
  auto deps = h.deps();
  deps.fetch_scan = [gate](const std::string&) {
    gate.wait();
    return tv::SignalByNumber{{"2.1", {95, 95, false}}};
  };
  {
    SignalController signal(std::move(deps));
    signal.set_channels({hdhr("a", "2.1")});
    REQUIRE(signal.scanning());
  }
  release.set_value();
  REQUIRE(tv::bg::wait_for_idle(test::scaled(2s)));
  test::pump_for(50ms);
  REQUIRE_FALSE(h.dots["a"].color);  // the late result was dropped
}
