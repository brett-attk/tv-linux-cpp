#include "model/channel.hpp"
#include "model/jellyfin.hpp"
#include "model/virtual_channel.hpp"
#include "test_support.hpp"

#include <fstream>
#include <set>

#include <catch2/catch_test_macros.hpp>

using json = nlohmann::json;
using tv::PlayOrder;
using tv::PoolItem;
using tv::ScheduleEntry;
using tv::VirtualChannel;

namespace {

constexpr std::int64_t kT0 = 1'765'000'800;  // a :00/:30 boundary

PoolItem episode(const std::string& id, const std::string& series, int s, int e,
                 std::int64_t runtime = 1320) {
  PoolItem p;
  p.id = id;
  p.title = series;
  p.series_id = series;
  p.season = s;
  p.episode = e;
  p.episode_title = "S" + std::to_string(s) + "E" + std::to_string(e);
  p.runtime = runtime;
  return p;
}

PoolItem movie(const std::string& id, const std::string& title, std::int64_t runtime = 6000) {
  PoolItem p;
  p.id = id;
  p.title = title;
  p.runtime = runtime;
  return p;
}

VirtualChannel channel(PlayOrder order, std::vector<PoolItem> pool) {
  VirtualChannel ch;
  ch.def.vid = "v1";
  ch.def.name = "Test";
  ch.def.order = order;
  ch.def.seed = 42;
  ch.pool = std::move(pool);
  return ch;
}

std::vector<std::string> ids(const std::vector<const PoolItem*>& order) {
  std::vector<std::string> out;
  for (const auto* p : order) {
    out.push_back(p->id);
  }
  return out;
}

std::vector<std::string> aired(const VirtualChannel& ch) {
  std::vector<std::string> out;
  for (const auto& e : ch.schedule) {
    if (!e.filler) {
      out.push_back(e.item_id);
    }
  }
  return out;
}

std::vector<PoolItem> big_pool(int n) {
  std::vector<PoolItem> pool;
  for (int i = 0; i < n; ++i) {
    pool.push_back(episode("e" + std::to_string(i), "S" + std::to_string(i % 3), 1, i));
  }
  return pool;
}

}  // namespace

TEST_CASE("virtual channel urls", "[virtual]") {
  tv::Channel c{"Sitcoms", tv::virtual_url("abc"), "id1", false};
  REQUIRE(tv::is_virtual(c));
  REQUIRE(tv::virtual_id(c) == "abc");
  REQUIRE_FALSE(tv::is_virtual(tv::Channel{"x", "http://1.2.3.4:5004/auto/v2.1", "i", false}));
  REQUIRE(tv::virtual_id(tv::Channel{"x", "http://h", "i", false}).empty());
  REQUIRE_FALSE(tv::parse_stream_url(c.url));
  REQUIRE_FALSE(tv::is_music(c));

  tv::Channel m{"Jazz", tv::music_url("m1"), "id2", false};
  REQUIRE(tv::is_music(m));
  REQUIRE(tv::is_virtual(m));  // scheduled like any virtual channel
  REQUIRE(tv::virtual_id(m) == "m1");
  REQUIRE_FALSE(tv::parse_stream_url(m.url));
}

TEST_CASE("sequential order interleaves series round-robin, movies last", "[virtual]") {
  auto ch = channel(PlayOrder::Sequential,
                    {episode("b2", "B", 1, 2), episode("a1", "A", 1, 1), movie("m2", "Zulu"),
                     episode("b1", "B", 1, 1), episode("a2", "A", 1, 2), episode("a3", "A", 2, 1),
                     movie("m1", "Alien")});
  REQUIRE(ids(tv::play_order(ch.def, ch.pool, 0)) ==
          std::vector<std::string>{"b1", "a1", "m1", "b2", "a2", "m2", "a3"});
  // Rounds do not change a sequential order.
  REQUIRE(ids(tv::play_order(ch.def, ch.pool, 5)) == ids(tv::play_order(ch.def, ch.pool, 0)));
}

TEST_CASE("shuffle is seeded, varies per round and avoids back-to-back repeats", "[virtual]") {
  auto ch = channel(PlayOrder::Shuffle, big_pool(20));
  const auto r0 = ids(tv::play_order(ch.def, ch.pool, 0));
  REQUIRE(r0 == ids(tv::play_order(ch.def, ch.pool, 0)));
  REQUIRE(r0 != ids(tv::play_order(ch.def, ch.pool, 1)));
  REQUIRE(std::set<std::string>(r0.begin(), r0.end()).size() == 20);
  ch.def.seed = 43;
  REQUIRE(r0 != ids(tv::play_order(ch.def, ch.pool, 0)));
  for (std::uint64_t round = 0; round < 50; ++round) {
    const auto order = tv::play_order(ch.def, ch.pool, round, "e7");
    REQUIRE(order.front()->id != "e7");
  }
}

TEST_CASE("schedule alternates items with filler breaks from an aligned start",
          "[virtual]") {
  auto ch = channel(PlayOrder::Sequential, {episode("a1", "A", 1, 1, 1320),
                                            episode("a2", "A", 1, 2, 1500)});
  tv::extend_schedule(ch, kT0 + 4 * 3600, kT0 + 1234);
  REQUIRE(ch.schedule.front().start == kT0);
  for (std::size_t i = 0; i < ch.schedule.size(); ++i) {
    const auto& e = ch.schedule[i];
    REQUIRE(e.filler == (i % 2 == 1));
    if (e.filler) {
      REQUIRE(e.end - e.start == 300);
    }
    if (i > 0) {
      REQUIRE(e.start == ch.schedule[i - 1].end);
    }
  }
  REQUIRE(ch.schedule.back().end >= kT0 + 4 * 3600);
  const auto a = aired(ch);
  REQUIRE(a[0] == "a1");
  REQUIRE(a[1] == "a2");
  REQUIRE(a[2] == "a1");  // loops
}

TEST_CASE("a zero-length break means items run back-to-back", "[virtual]") {
  auto ch = channel(PlayOrder::Sequential, {movie("m", "M", 100)});
  ch.def.filler_seconds = 0;
  tv::extend_schedule(ch, kT0 + 1000, kT0);
  REQUIRE(ch.schedule.size() == 10);
  for (const auto& e : ch.schedule) {
    REQUIRE_FALSE(e.filler);
  }
}

TEST_CASE("extending in pieces gives the same schedule as all at once", "[virtual]") {
  for (auto order : {PlayOrder::Sequential, PlayOrder::Shuffle}) {
    auto whole = channel(order, big_pool(7));
    tv::extend_schedule(whole, kT0 + 3 * 86400, kT0);
    auto pieces = channel(order, big_pool(7));
    for (std::int64_t until = kT0 + 3600; until < kT0 + 3 * 86400; until += 5000) {
      tv::extend_schedule(pieces, until, kT0);
    }
    tv::extend_schedule(pieces, kT0 + 3 * 86400, kT0);
    REQUIRE(aired(pieces) == aired(whole));

    // Round boundaries never repeat an item back-to-back in shuffle mode.
    const auto a = aired(whole);
    for (std::size_t i = 1; i < a.size(); ++i) {
      REQUIRE(a[i] != a[i - 1]);
    }
  }
}

TEST_CASE("library changes continue from the last aired item", "[virtual]") {
  auto ch = channel(PlayOrder::Sequential,
                    {episode("a1", "A", 1, 1), episode("a2", "A", 1, 2), episode("a3", "A", 1, 3),
                     episode("a4", "A", 1, 4)});
  tv::extend_schedule(ch, kT0 + 1, kT0);  // airs a1
  tv::extend_schedule(ch, ch.schedule.back().end + 1, kT0);  // a2
  REQUIRE(aired(ch) == std::vector<std::string>{"a1", "a2"});
  // a new episode 0 appears before a2 in order, and a3 is removed
  ch.pool = {episode("a0", "A", 0, 9), episode("a1", "A", 1, 1), episode("a2", "A", 1, 2),
             episode("a4", "A", 1, 4)};
  tv::extend_schedule(ch, ch.schedule.back().end + 1, kT0);
  REQUIRE(aired(ch).back() == "a4");

  // The last aired item itself is removed: what slid into its place airs.
  ch.pool = {episode("a1", "A", 1, 1), episode("a2", "A", 1, 2), episode("a5", "A", 1, 5),
             episode("a6", "A", 1, 6)};
  tv::extend_schedule(ch, ch.schedule.back().end + 1, kT0);
  REQUIRE(aired(ch).back() == "a6");
}

TEST_CASE("update_schedule prunes, refills and restarts after a long gap", "[virtual]") {
  auto ch = channel(PlayOrder::Sequential, big_pool(5));
  REQUIRE(tv::update_schedule(ch, kT0));
  REQUIRE(ch.schedule.front().start == kT0);
  REQUIRE(ch.schedule.back().end >= kT0 + tv::kScheduleHorizon);
  // Nothing to do while plenty remains.
  REQUIRE_FALSE(tv::update_schedule(ch, kT0 + 3600));
  // Six days later (about a day left): old entries dropped, topped up.
  const auto later = kT0 + 6 * 86400 + 600;
  REQUIRE(tv::update_schedule(ch, later));
  REQUIRE(ch.schedule.front().end >= later - tv::kScheduleKeepPast);
  REQUIRE(ch.schedule.back().end >= later + tv::kScheduleHorizon);
  REQUIRE(tv::entry_at(ch.schedule, later) >= 0);
  // Away for longer than the plan covers: restarts at the most recent half
  // hour, and the order continues.
  const auto last = ch.cursor.last_item_id;
  const auto much_later = later + tv::kScheduleHorizon + 30 * 86400 + 100;
  REQUIRE(tv::update_schedule(ch, much_later));
  REQUIRE(ch.schedule.front().start == much_later - (much_later % 1800));
  REQUIRE(ch.schedule.front().item_id != last);
  // Pruning alone is not a change to save; old entries go in batches.
  {
    auto steady = channel(PlayOrder::Sequential, big_pool(5));
    tv::update_schedule(steady, kT0);
    int saves = 0;
    for (std::int64_t t = kT0; t < kT0 + 3 * 86400; t += 30) {  // the 30 s tick, 3 days
      saves += tv::update_schedule(steady, t) ? 1 : 0;
      REQUIRE(steady.schedule.front().end >=
              t - tv::kScheduleKeepPast - tv::kSchedulePruneBatch - 7200);
    }
    REQUIRE(saves <= 4);  // about once a day (the top-up)
    REQUIRE(steady.schedule.front().end < kT0 + 3 * 86400 - tv::kScheduleKeepPast);
  }
  // Empty pool: nothing scheduled, nothing crashes.
  auto empty = channel(PlayOrder::Shuffle, {});
  REQUIRE_FALSE(tv::update_schedule(empty, kT0));
  REQUIRE(tv::virtual_now_next(empty.schedule, kT0).empty());
}

TEST_CASE("entry_at and now/next follow the schedule boundaries", "[virtual]") {
  auto ch = channel(PlayOrder::Sequential, {episode("a1", "A", 1, 1, 1000),
                                            episode("a2", "A", 1, 2, 1000)});
  tv::extend_schedule(ch, kT0 + 5000, kT0);
  REQUIRE(tv::entry_at(ch.schedule, kT0 - 1) == -1);
  REQUIRE(tv::entry_at(ch.schedule, kT0) == 0);
  REQUIRE(tv::entry_at(ch.schedule, kT0 + 999) == 0);
  REQUIRE(tv::entry_at(ch.schedule, kT0 + 1000) == 1);  // break
  REQUIRE(tv::entry_at(ch.schedule, kT0 + 1300) == 2);
  REQUIRE(tv::entry_at(ch.schedule, ch.schedule.back().end) == -1);

  auto during = tv::virtual_now_next(ch.schedule, kT0 + 10);
  REQUIRE(during.now->episode_title == "S1E1");
  REQUIRE(during.next->episode_title == "S1E2");
  auto in_break = tv::virtual_now_next(ch.schedule, kT0 + 1100);
  REQUIRE_FALSE(in_break.now);
  REQUIRE(in_break.next->start == kT0 + 1300);
  REQUIRE(tv::format_now_line(in_break).rfind("Next: A", 0) == 0);
  auto before = tv::virtual_now_next(ch.schedule, kT0 - 100);
  REQUIRE(before.next->start == kT0);

  const auto progs = tv::virtual_programs(ch.schedule, kT0 + 500, kT0 + 1400);
  REQUIRE(progs.size() == 3);
  REQUIRE(progs[1].filler);
  REQUIRE(progs[1].title == "Coming up next");
}

TEST_CASE("virtual channel files round-trip and tolerate damage", "[virtual]") {
  test::TempDir dir("tv-virtual-files");
  auto ch = channel(PlayOrder::Shuffle, big_pool(4));
  ch.def.sources = {{tv::SourceKind::Genre, "Comedy", "Comedy"},
                    {tv::SourceKind::Series, "s1", "Seinfeld"}};
  ch.def.seed = 0xF00DF00DF00DF00Dull;
  ch.def.filler_seconds = 120;
  ch.pool[0].overview = "Plot";
  tv::update_schedule(ch, kT0);
  tv::save_virtual_channel(ch, dir.path());

  const auto loaded = tv::load_virtual_channel(tv::virtual_channel_path("v1", dir.path()));
  REQUIRE(loaded);
  REQUIRE(loaded->def.sources == ch.def.sources);
  REQUIRE(loaded->def.seed == ch.def.seed);
  REQUIRE(loaded->def.order == PlayOrder::Shuffle);
  REQUIRE(loaded->def.filler_seconds == 120);
  REQUIRE(loaded->pool.size() == 4);
  REQUIRE(loaded->pool[0].overview == "Plot");
  REQUIRE(loaded->cursor.last_item_id == ch.cursor.last_item_id);
  REQUIRE(aired(*loaded) == aired(ch));
  REQUIRE(loaded->schedule.size() == ch.schedule.size());

  // Continuing after a reload matches continuing in memory.
  auto reloaded = *loaded;
  tv::extend_schedule(reloaded, kT0 + 10 * 86400, kT0);
  tv::extend_schedule(ch, kT0 + 10 * 86400, kT0);
  REQUIRE(aired(reloaded) == aired(ch));

  { std::ofstream(dir.path() / "broken.json") << "{nope"; }
  { std::ofstream(dir.path() / "notes.txt") << "x"; }
  REQUIRE(tv::load_virtual_channels(dir.path()).size() == 1);
  REQUIRE(tv::remove_virtual_channel("v1", dir.path()));
  REQUIRE_FALSE(tv::remove_virtual_channel("v1", dir.path()));
  REQUIRE(tv::new_virtual_id().size() == 16);
  REQUIRE(tv::new_virtual_id() != tv::new_virtual_id());
}

TEST_CASE("build_pool expands movie genres, series, movies and collections", "[virtual]") {
  tv::JellyfinAuth auth;
  auth.server_url = "http://jf:8096";
  auth.user_id = "u";
  auth.access_token = "t";
  auto reply = [](const std::string& items) { return json::parse("{\"Items\":" + items + "}"); };
  tv::JellyfinClient client(auth, [&](const tv::HttpRequest& r) -> json {
    const auto& u = r.url;
    if (u.find("/Shows/s1/") != std::string::npos) {
      return reply(R"([{"Id":"e1","Type":"Episode","SeriesId":"s1","SeriesName":"Seinfeld",
                        "ParentIndexNumber":1,"IndexNumber":1,"RunTimeTicks":13200000000},
                       {"Id":"e0","Type":"Episode","SeriesId":"s1","ParentIndexNumber":1,
                        "IndexNumber":2}])");
    }
    if (u.find("/Shows/s2/") != std::string::npos) {
      return reply(R"([{"Id":"f1","Type":"Episode","SeriesId":"s2","SeriesName":"Frasier",
                        "ParentIndexNumber":1,"IndexNumber":1,"RunTimeTicks":13200000000}])");
    }
    if (u.find("Ids=m1") != std::string::npos) {
      return reply(R"([{"Id":"m1","Type":"Movie","Name":"Alien","ProductionYear":1979,
                        "RunTimeTicks":70000000000}])");
    }
    if (u.find("ParentId=c1") != std::string::npos) {
      return reply(R"([{"Id":"s2","Type":"Series","Name":"Frasier"},
                       {"Id":"m1","Type":"Movie","Name":"Alien","RunTimeTicks":70000000000},
                       {"Id":"x","Type":"Book","RunTimeTicks":5}])");
    }
    if (u.find("Genres=Comedy") != std::string::npos &&
        u.find("IncludeItemTypes=Series") != std::string::npos) {
      return reply(R"([{"Id":"s1","Type":"Series","Name":"Seinfeld"}])");  // must not be used
    }
    if (u.find("Genres=Comedy") != std::string::npos &&
        u.find("IncludeItemTypes=Movie") != std::string::npos) {
      return reply(R"([{"Id":"g1","Type":"Movie","Name":"Airplane!","ProductionYear":1980,
                        "RunTimeTicks":52000000000}])");
    }
    return reply("[]");
  });
  tv::VirtualChannelDef def;
  def.name = "Mix";
  def.sources = {{tv::SourceKind::Genre, "Comedy", "Comedy"},
                 {tv::SourceKind::Movie, "m1", "Alien"},
                 {tv::SourceKind::Collection, "c1", "Faves"},
                 {tv::SourceKind::Movie, "gone", "Deleted"}};
  const auto pool = tv::build_pool(def, client);
  std::vector<std::string> got;
  for (const auto& p : pool) {
    got.push_back(p.id);
  }
  // The Comedy genre brings its movies only (no Seinfeld episodes).
  REQUIRE(got == std::vector<std::string>{"g1", "m1", "f1"});
  REQUIRE(pool[0].title == "Airplane! (1980)");
  REQUIRE(pool[0].runtime == 5200);
  REQUIRE(pool[1].title == "Alien (1979)");
  REQUIRE(pool[1].series_id.empty());
  REQUIRE(pool[2].title == "Frasier");
  REQUIRE(pool[2].episode_title == "S1E1");
}

// ---- music ------------------------------------------------------------------------

namespace {

PoolItem song(const std::string& id, std::int64_t runtime = 200) {
  PoolItem p;
  p.id = id;
  p.title = "Song " + id;
  p.episode_title = "Artist \xc2\xb7 Album";
  p.series_id = "album";
  p.runtime = runtime;
  p.art_id = "al-" + id;
  return p;
}

VirtualChannel music_channel(PlayOrder order, std::vector<PoolItem> pool) {
  VirtualChannel ch;
  ch.def = tv::default_def(tv::Provider::Navidrome);
  ch.def.vid = "m1";
  ch.def.name = "Jazz";
  ch.def.order = order;
  ch.def.seed = 9;
  ch.pool = std::move(pool);
  return ch;
}

}  // namespace

TEST_CASE("music defaults: two-minute station breaks every half hour, 90 days ahead",
          "[virtual][music]") {
  const auto def = tv::default_def(tv::Provider::Navidrome);
  REQUIRE(def.music());
  REQUIRE(def.filler_seconds == 120);
  REQUIRE(def.break_every_seconds == 1800);
  REQUIRE(tv::schedule_horizon(def) == 90 * 86400);
  const auto video = tv::default_def(tv::Provider::Jellyfin);
  REQUIRE_FALSE(video.music());
  REQUIRE(video.break_every_seconds == 0);
  REQUIRE(tv::schedule_horizon(video) == 365 * 86400);
}

TEST_CASE("sequential music plays in pool order, not album round-robin", "[virtual][music]") {
  auto a = song("a");
  auto b = song("b");
  b.series_id = "other-album";
  auto c = song("c");
  const auto ch = music_channel(PlayOrder::Sequential, {a, b, c});
  REQUIRE(ids(tv::play_order(ch.def, ch.pool, 0)) == std::vector<std::string>{"a", "b", "c"});
}

TEST_CASE("songs play back-to-back with a station break once enough has aired",
          "[virtual][music]") {
  // 200 s songs, a 120 s break once 600 s of music has played.
  auto ch = music_channel(PlayOrder::Sequential, {song("a"), song("b"), song("c"), song("d")});
  ch.def.break_every_seconds = 600;
  tv::extend_schedule(ch, kT0 + 3600, kT0);
  std::string pattern;
  for (const auto& e : ch.schedule) {
    pattern += e.filler ? "B" : "s";
  }
  REQUIRE(pattern.rfind("sssBsssBsss", 0) == 0);
  for (std::size_t i = 1; i < ch.schedule.size(); ++i) {
    REQUIRE(ch.schedule[i].start == ch.schedule[i - 1].end);  // contiguous
  }
  const auto& first_break = ch.schedule[3];
  REQUIRE(first_break.filler);
  REQUIRE(first_break.end - first_break.start == 120);

  // Planned in pieces, the breaks fall in the same places.
  auto pieces = music_channel(PlayOrder::Sequential, {song("a"), song("b"), song("c"), song("d")});
  pieces.def.break_every_seconds = 600;
  for (std::int64_t until = kT0 + 250; until <= kT0 + 3600; until += 250) {
    tv::extend_schedule(pieces, until, kT0);
  }
  tv::extend_schedule(pieces, kT0 + 3600, kT0);
  REQUIRE(pieces.schedule.size() == ch.schedule.size());
  for (std::size_t i = 0; i < ch.schedule.size(); ++i) {
    REQUIRE(pieces.schedule[i].start == ch.schedule[i].start);
    REQUIRE(pieces.schedule[i].filler == ch.schedule[i].filler);
  }
}

TEST_CASE("a music channel plans 90 days and tops up daily", "[virtual][music]") {
  auto ch = music_channel(PlayOrder::Shuffle, {song("a", 240), song("b", 180), song("c", 300)});
  REQUIRE(tv::update_schedule(ch, kT0));
  REQUIRE(ch.schedule.back().end >= kT0 + tv::kMusicScheduleHorizon);
  REQUIRE(ch.schedule.back().end < kT0 + tv::kMusicScheduleHorizon + 3600);
  REQUIRE_FALSE(tv::update_schedule(ch, kT0 + 3600));  // nothing to do an hour later
  const auto next_day = kT0 + 86400 + 3600;
  REQUIRE(tv::update_schedule(ch, next_day));  // a day later: topped up
  REQUIRE(ch.schedule.back().end >= next_day + tv::kMusicScheduleHorizon);

  // The same seed gives the same plan.
  auto again = music_channel(PlayOrder::Shuffle, {song("a", 240), song("b", 180), song("c", 300)});
  tv::update_schedule(again, kT0);
  auto fresh = music_channel(PlayOrder::Shuffle, {song("a", 240), song("b", 180), song("c", 300)});
  tv::update_schedule(fresh, kT0);
  REQUIRE(aired(again) == aired(fresh));
}

TEST_CASE("rebuilding a music schedule keeps the break rhythm", "[virtual][music]") {
  auto ch = music_channel(PlayOrder::Sequential, {song("a"), song("b"), song("c")});
  ch.def.break_every_seconds = 600;
  tv::extend_schedule(ch, kT0 + 7200, kT0);
  // Mid-way through the second song: 400 s since the last break once it ends.
  tv::truncate_schedule(ch, kT0 + 250);
  REQUIRE(ch.schedule.size() == 2);
  REQUIRE(ch.cursor.since_break == 400);
  tv::extend_schedule(ch, kT0 + 7200, kT0);
  REQUIRE_FALSE(ch.schedule[2].filler);
  REQUIRE(ch.schedule[3].filler);  // the break after the third song, as before
}

TEST_CASE("music channel files round-trip; older files load as Jellyfin", "[virtual][music]") {
  test::TempDir dir("tv-cpp-test-music-files");
  auto ch = music_channel(PlayOrder::Shuffle, {song("a"), song("b")});
  ch.def.break_every_seconds = 900;
  ch.def.filler_seconds = 60;
  tv::extend_schedule(ch, kT0 + 3600, kT0);
  tv::save_virtual_channel(ch, dir.path());
  const auto loaded = tv::load_virtual_channel(tv::virtual_channel_path("m1", dir.path()));
  REQUIRE(loaded);
  REQUIRE(loaded->def.provider == tv::Provider::Navidrome);
  REQUIRE(loaded->def.break_every_seconds == 900);
  REQUIRE(loaded->def.filler_seconds == 60);
  REQUIRE(loaded->pool.at(0).art_id == "al-a");
  REQUIRE(loaded->cursor.since_break == ch.cursor.since_break);

  // A file written before music channels existed.
  const auto old_path = dir.path() / "old.json";
  std::ofstream(old_path) << R"({"version": 1, "id": "old", "name": "Sitcoms",
      "sources": [{"kind": "series", "id": "s1", "label": "Show"}], "order": "sequential",
      "seed": 1, "filler_seconds": 300, "pool": [], "schedule": []})";
  const auto old = tv::load_virtual_channel(old_path);
  REQUIRE(old);
  REQUIRE(old->def.provider == tv::Provider::Jellyfin);
  REQUIRE(old->def.break_every_seconds == 0);
  REQUIRE(old->def.filler_seconds == 300);
}

namespace {

bool same_plan(const VirtualChannel& a, const VirtualChannel& b) {
  if (a.schedule.size() != b.schedule.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.schedule.size(); ++i) {
    const auto& x = a.schedule[i];
    const auto& y = b.schedule[i];
    if (x.start != y.start || x.end != y.end || x.filler != y.filler || x.item_id != y.item_id) {
      return false;
    }
  }
  return a.cursor.round == b.cursor.round && a.cursor.last_item_id == b.cursor.last_item_id &&
         a.cursor.round_avoid == b.cursor.round_avoid &&
         a.cursor.since_break == b.cursor.since_break;
}

VirtualChannel music_channel(PlayOrder order, std::int64_t break_every) {
  std::vector<PoolItem> pool;
  for (int i = 0; i < 40; ++i) {
    pool.push_back(movie("t" + std::to_string(i), "Track " + std::to_string(i), 150 + i * 7));
  }
  auto ch = channel(order, std::move(pool));
  ch.def.provider = tv::Provider::Navidrome;
  ch.def.break_every_seconds = break_every;
  return ch;
}

}  // namespace

TEST_CASE("planning from a snapshot matches planning in place", "[virtual][schedule]") {
  std::vector<VirtualChannel> channels;
  for (auto order : {PlayOrder::Sequential, PlayOrder::Shuffle}) {
    channels.push_back(channel(order, {episode("a1", "A", 1, 1), episode("a2", "A", 1, 2),
                                       episode("b1", "B", 1, 1), movie("m1", "M", 5400)}));
    channels.push_back(music_channel(order, 0));
    channels.push_back(music_channel(order, 15 * 60));  // a break every few songs
  }
  for (const auto& base : channels) {
    auto planned = base;
    tv::update_schedule(planned, kT0);
    REQUIRE_FALSE(planned.schedule.empty());

    // Top-up a day and a half later: prune on the UI thread, plan the rest.
    const auto later = kT0 + tv::schedule_horizon(planned.def) - tv::kScheduleRefillMargin + 3600;
    auto in_place = planned;
    REQUIRE(tv::update_schedule(in_place, later));
    auto split = planned;
    tv::prune_schedule(split, later);
    REQUIRE(tv::schedule_due(split, later));
    auto snap = tv::plan_snapshot(split, std::nullopt);
    REQUIRE(snap.channel.schedule.size() <= 1);  // never the whole year
    tv::update_schedule(snap.channel, later);
    tv::apply_plan(split, std::move(snap));
    REQUIRE(same_plan(in_place, split));
    REQUIRE_FALSE(tv::schedule_due(split, later));

    // Replans after what airs at several moments, mid-item and mid-break.
    for (std::int64_t at : {kT0, kT0 + 1, kT0 + 777, kT0 + 3 * 3600 + 15,
                            kT0 + tv::kSchedulePinned, kT0 + tv::kSchedulePinned + 4321}) {
      auto expected = planned;
      tv::truncate_schedule(expected, at);
      tv::extend_schedule(expected, kT0 + tv::schedule_horizon(expected.def), kT0);
      auto got = planned;
      auto part = tv::plan_snapshot(got, at);
      REQUIRE(part.channel.schedule.size() < 64);
      tv::truncate_schedule(part.channel, at);
      tv::extend_schedule(part.channel, kT0 + tv::schedule_horizon(part.channel.def), kT0);
      tv::apply_plan(got, std::move(part));
      INFO("replan at +" << (at - kT0) << " s, " << base.def.break_every_seconds << " s breaks");
      REQUIRE(same_plan(expected, got));
    }
  }

  // An empty schedule is planned whole.
  auto empty = channels.front();
  auto snap = tv::plan_snapshot(empty, std::nullopt);
  REQUIRE(snap.replace_all);
  tv::update_schedule(snap.channel, kT0);
  tv::apply_plan(empty, std::move(snap));
  auto direct = channels.front();
  tv::update_schedule(direct, kT0);
  REQUIRE(same_plan(direct, empty));
}
