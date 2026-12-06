#include "presenter/virtual_controller.hpp"
#include "test_support.hpp"

#include <atomic>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;
using tv::Channel;
using tv::MediaEvent;
using tv::PlayOptions;
using tv::PoolItem;
using tv::VirtualController;

namespace {

constexpr std::int64_t kT0 = 1'800'000'000;  // a :00 boundary

PoolItem item(const std::string& id, std::int64_t runtime) {
  PoolItem p;
  p.id = id;
  p.title = "Show " + id;
  p.series_id = "s";
  p.season = 1;
  p.episode = static_cast<int>(id.back() - '0');
  p.episode_title = "S1E" + std::to_string(p.episode);
  p.runtime = runtime;
  return p;
}

tv::JellyfinAuth auth() {
  tv::JellyfinAuth a;
  a.server_url = "http://jf:8096";
  a.user_id = "u";
  a.device_id = "d";
  a.access_token = "tok";
  return a;
}

/** A fake player and screen recording what the controller asks for. */
struct Harness {
  test::TempDir dir{"tv-cpp-test-virtual-ctl"};
  std::int64_t now = kT0;
  int gen = 0;
  struct Play {
    std::string url;
    PlayOptions options;
    int gen;
  };
  std::vector<Play> plays;
  std::vector<std::string> cards;
  std::vector<double> seeks;
  std::optional<double> position;
  std::map<std::string, std::string> lines;
  std::string playing;
  std::atomic<int> fetches{0};
  std::vector<PoolItem> fetched_pool{item("a1", 1200), item("a2", 1200)};
  bool fetch_unauthorized = false;
  VirtualController::ItemStatus status = VirtualController::ItemStatus::Missing;

  VirtualController::Deps deps(bool with_dir = true) {
    VirtualController::Deps d;
    d.show_channel = [this](const std::string& id, const std::string& line,
                            const std::string&) { lines[id] = line; };
    d.show_playing = [this](const std::string& details) { playing = details; };
    d.play = [this](const std::string& url, const PlayOptions& options) {
      plays.push_back({url, options, ++gen});
      return gen;
    };
    d.show_card = [this](const std::string& text) {
      cards.push_back(text);
      return ++gen;
    };
    d.seek = [this](double s) { seeks.push_back(s); };
    d.query_position = [this](std::function<void(std::optional<double>)> done) {
      done(position);
    };
    d.fetch_pool = [this](const tv::VirtualChannelDef&, const tv::JellyfinAuth&) {
      ++fetches;
      if (fetch_unauthorized) {
        throw tv::JellyfinError("expired", false, true);
      }
      return fetched_pool;
    };
    d.check_item = [this](const std::string&, const tv::JellyfinAuth&) { return status; };
    if (with_dir) {
      d.dir = dir.path();
    }
    d.clock = [this] { return now; };
    d.tick = 20ms;
    return d;
  }
};

tv::VirtualChannelDef def(const std::string& vid = "v1") {
  tv::VirtualChannelDef d;
  d.vid = vid;
  d.name = "Sitcoms";
  d.sources = {{tv::SourceKind::Series, "s", "Show"}};
  d.seed = 7;
  return d;
}

Channel row(const std::string& vid = "v1") { return {"Sitcoms", tv::virtual_url(vid), "row1", false}; }

}  // namespace

TEST_CASE("tuning joins the item airing now at the scheduled offset", "[virtual][controller]") {
  test::LogCapture logs;
  Harness h;
  VirtualController ctl(h.deps());
  REQUIRE(test::pump_until([&] { return ctl.ready(); }));  // files read
  ctl.set_auth(auth());
  ctl.create(def(), {item("a1", 1200), item("a2", 1200)});
  ctl.set_channels({row()});
  REQUIRE(h.lines["row1"].find("Show a1") != std::string::npos);

  h.now = kT0 + 600;  // 10 minutes into a1
  ctl.tune(row());
  REQUIRE(h.plays.size() == 1);
  REQUIRE(h.plays[0].url == "http://jf:8096/Videos/a1/stream?static=true");
  REQUIRE(h.plays[0].options.live);
  REQUIRE(*h.plays[0].options.start == 600.0);
  REQUIRE(h.plays[0].options.headers.at(0).find("Token=\"tok\"") != std::string::npos);
  REQUIRE(h.plays[0].url.find("tok") == std::string::npos);
  REQUIRE(h.playing.find("Show a1") != std::string::npos);
  REQUIRE_FALSE(logs.contains("tok\""));
}

TEST_CASE("breaks show a coming-up-next card, then the next item starts", "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.set_auth(auth());
  ctl.create(def(), {item("a1", 1200), item("a2", 1200)});
  ctl.set_channels({row()});

  h.now = kT0 + 1200 + 60;  // in the break after a1
  ctl.tune(row());
  REQUIRE(h.plays.empty());
  REQUIRE(h.cards.size() == 1);
  REQUIRE(h.cards[0].find("COMING UP NEXT") != std::string::npos);
  REQUIRE(h.cards[0].find("Show a2") != std::string::npos);
  REQUIRE(h.cards[0].find("S1E2") != std::string::npos);
  REQUIRE(h.cards[0].find("4:00") != std::string::npos);  // countdown
  REQUIRE(h.cards[0].find("Sitcoms") != std::string::npos);

  // The break ends: the tick notices and a2 starts from the top.
  h.now = kT0 + 1500;
  REQUIRE(test::pump_until([&] { return !h.plays.empty(); }));
  REQUIRE(h.plays[0].url.find("/Videos/a2/") != std::string::npos);
  REQUIRE_FALSE(h.plays[0].options.start);
}

TEST_CASE("a file that ends early leaves the break card up until its slot ends",
          "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.set_auth(auth());
  ctl.create(def(), {item("a1", 1200), item("a2", 1200)});
  h.now = kT0 + 10;
  ctl.tune(row());
  const int gen = h.plays.at(0).gen;

  h.now = kT0 + 1100;  // 100 s before the slot ends
  ctl.on_media_event({MediaEvent::Kind::Ended, gen, ""});
  REQUIRE(h.cards.size() == 1);
  REQUIRE(h.cards[0].find("Show a2") != std::string::npos);
  // Stale events from an earlier generation are ignored.
  ctl.on_media_event({MediaEvent::Kind::Failed, gen - 1, "x"});
  REQUIRE(h.cards.size() == 1);
}

TEST_CASE("playback that drifts from the schedule is corrected", "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.set_auth(auth());
  ctl.create(def(), {item("a1", 1200), item("a2", 1200)});
  h.now = kT0 + 300;
  ctl.tune(row());
  const int gen = h.plays.at(0).gen;

  // Loading took 4 s: on load it is put back on schedule (2 s tolerance).
  h.position = 300.0;
  h.now = kT0 + 304;
  ctl.on_media_event({MediaEvent::Kind::Loaded, gen, ""});
  REQUIRE(test::pump_until([&] { return !h.seeks.empty(); }));
  REQUIRE(h.seeks.back() == 304.0);

  // Small drift is left alone on ticks...
  h.position = 306.0;
  h.now = kT0 + 310;
  test::pump_for(80ms);
  REQUIRE(h.seeks.size() == 1);
  // ...a large one (e.g. buffering stall) is corrected.
  h.position = 290.0;
  REQUIRE(test::pump_until([&] { return h.seeks.size() == 2; }));
  REQUIRE(h.seeks.back() == 310.0);
}

TEST_CASE("failures show stand-by cards that explain the cause", "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.create(def(), {item("a1", 1200), item("a2", 1200)});

  // Not signed in: no request is made.
  h.now = kT0 + 5;
  ctl.tune(row());
  REQUIRE(h.plays.empty());
  REQUIRE(h.cards.back().find("SIGN IN TO JELLYFIN") != std::string::npos);

  // Signing in tunes the item.
  ctl.set_auth(auth());
  REQUIRE(h.plays.size() == 1);

  // The item fails to load and turns out to be gone from the library.
  ctl.on_media_event({MediaEvent::Kind::Failed, h.plays[0].gen, "loading failed"});
  REQUIRE(h.cards.back().find("PLEASE STAND BY") != std::string::npos);
  REQUIRE(test::pump_until(
      [&] { return h.cards.back().find("no longer in the library") != std::string::npos; }));

  // A server that cannot be reached is "off the air".
  h.status = VirtualController::ItemStatus::Unreachable;
  h.now = kT0 + 1500 + 5;  // a2
  ctl.untune();
  ctl.tune(row());
  ctl.on_media_event({MediaEvent::Kind::Failed, h.plays.back().gen, "x"});
  REQUIRE(test::pump_until(
      [&] { return h.cards.back().find("OFF THE AIR") != std::string::npos; }));
}

TEST_CASE("channels persist, refresh their pool and can be rebuilt", "[virtual][controller]") {
  Harness h;
  {
    VirtualController ctl(h.deps());
    ctl.create(def(), {item("a1", 1200)});
    REQUIRE(test::pump_until([&] { return tv::bg::in_flight() == 0; }));
  }
  REQUIRE(std::filesystem::exists(tv::virtual_channel_path("v1", h.dir.path())));

  // A day later the pool is refreshed from Jellyfin once signed in.
  h.now = kT0 + tv::kPoolRefreshInterval + 10;
  VirtualController ctl(h.deps());
  REQUIRE(test::pump_until([&] { return ctl.find("v1") != nullptr; }));  // loaded in the background
  REQUIRE(ctl.find("v1")->pool.size() == 1);
  ctl.set_auth(auth());
  REQUIRE(test::pump_until([&] { return ctl.find("v1")->pool.size() == 2; }));
  REQUIRE(h.fetches == 1);
  test::pump_for(80ms);
  REQUIRE(h.fetches == 1);  // fresh now: no more fetches

  // Rebuild keeps what is airing and replans the rest with a fresh pool.
  h.fetched_pool = {item("a1", 1200), item("a2", 1200), item("a3", 1200)};
  const auto airing = tv::entry_at(ctl.find("v1")->schedule, h.now);
  const auto airing_start = ctl.find("v1")->schedule.at(static_cast<size_t>(airing)).start;
  ctl.rebuild("v1");
  REQUIRE(test::pump_until([&] { return ctl.find("v1")->pool.size() == 3; }));
  const auto& sched = ctl.find("v1")->schedule;
  REQUIRE(sched.at(static_cast<size_t>(tv::entry_at(sched, h.now))).start == airing_start);
  REQUIRE(sched.back().end >= h.now + tv::kScheduleHorizon);

  // An expired sign-in keeps the old pool.
  h.fetch_unauthorized = true;
  ctl.rebuild("v1");
  test::pump_for(80ms);
  REQUIRE(ctl.find("v1")->pool.size() == 3);

  ctl.forget("v1");
  REQUIRE_FALSE(ctl.find("v1"));
  REQUIRE(test::pump_until([&] { return tv::bg::in_flight() == 0; }));
  REQUIRE_FALSE(std::filesystem::exists(tv::virtual_channel_path("v1", h.dir.path())));
}

TEST_CASE("rows show now/next or why a channel is empty", "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.set_channels({row("v1"), row("missing"), {"HD", "http://1.2.3.4:5004/auto/v2.1", "hd", false}});
  REQUIRE(h.lines.count("hd") == 0);
  ctl.create(def("v1"), {});
  ctl.set_channels({row("v1"), {"Gone", tv::virtual_url("missing"), "row2", false}});
  REQUIRE(h.lines["row1"] == "Sign in to Jellyfin");
  REQUIRE(h.lines["row2"].find("Schedule missing") != std::string::npos);
  // An empty channel tuned shows the off-air card instead of failing.
  ctl.tune(row("v1"));
  REQUIRE(h.cards.back().find("OFF THE AIR") != std::string::npos);
}

TEST_CASE("update replans from now with the new definition", "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.create(def(), {item("a1", 1200), item("a2", 1200)});
  auto d = def();
  d.name = "Renamed";
  d.filler_seconds = 0;
  h.now = kT0 + 100;
  ctl.update(d, {item("a1", 1200), item("a2", 1200), item("a3", 1200)});
  const auto* ch = ctl.find("v1");
  REQUIRE(ch->def.name == "Renamed");
  REQUIRE(ch->pool.size() == 3);
  // The airing item and its break are kept; afterwards no breaks.
  REQUIRE(ch->schedule.at(0).item_id == "a1");
  REQUIRE(ch->schedule.at(1).filler);
  for (size_t i = 2; i < ch->schedule.size(); ++i) {
    REQUIRE_FALSE(ch->schedule[i].filler);
  }
  REQUIRE(ch->schedule.at(2).item_id == "a2");
}

TEST_CASE("library changes keep the coming week and replan the rest", "[virtual][controller]") {
  Harness h;
  VirtualController ctl(h.deps(false));
  ctl.create(def(), {item("a1", 1200)});
  REQUIRE(ctl.find("v1")->schedule.back().end >= kT0 + tv::kScheduleHorizon);

  h.now = kT0 + tv::kPoolRefreshInterval + 10;
  h.fetched_pool = {item("a2", 1200)};  // a1 removed, a2 added
  ctl.set_auth(auth());
  REQUIRE(test::pump_until([&] { return ctl.find("v1")->pool.front().id == "a2"; }));
  const auto& sched = ctl.find("v1")->schedule;
  bool a2_after_week = false;
  for (const auto& e : sched) {
    if (e.filler) {
      continue;
    }
    if (e.start <= h.now + tv::kSchedulePinned) {
      REQUIRE(e.item_id == "a1");  // the coming week is unchanged
    } else {
      REQUIRE(e.item_id == "a2");
      a2_after_week = true;
    }
  }
  REQUIRE(a2_after_week);
  REQUIRE(sched.back().end >= h.now + tv::kScheduleRefill);
}

TEST_CASE("channel files load in the background; a tune waits for them", "[virtual][controller]") {
  test::LogCapture logs;
  Harness h;
  {
    VirtualController ctl(h.deps());
    ctl.create(def(), {item("a1", 1200)});
    REQUIRE(test::pump_until([&] { return tv::bg::in_flight() == 0; }));
  }
  h.now = kT0 + 300;
  VirtualController ctl(h.deps());
  ctl.set_auth(auth());
  ctl.set_channels({row()});
  ctl.tune(row());  // before the files are read
  REQUIRE(h.plays.empty());
  REQUIRE(h.lines["row1"].find("Loading") != std::string::npos);
  REQUIRE(test::pump_until([&] { return !h.plays.empty(); }));
  REQUIRE(*h.plays[0].options.start == 300.0);
  REQUIRE(h.lines["row1"].find("Show a1") != std::string::npos);
  REQUIRE(logs.contains("Loaded 1 virtual channel(s) in"));
}

TEST_CASE("a channel removed while loading stays removed", "[virtual][controller]") {
  Harness h;
  {
    VirtualController ctl(h.deps());
    ctl.create(def(), {item("a1", 1200)});
    REQUIRE(test::pump_until([&] { return tv::bg::in_flight() == 0; }));
  }
  VirtualController ctl(h.deps());
  ctl.forget("v1");
  REQUIRE_FALSE(ctl.ready());
  REQUIRE(test::pump_until([&] { return ctl.ready(); }));
  REQUIRE(ctl.find("v1") == nullptr);
}
