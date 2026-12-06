#include "infra/log.hpp"
#include "model/hdhr_guide.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <ctime>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <spdlog/sinks/ostream_sink.h>

using nlohmann::json;
using tv::GuideProgram;

namespace {

GuideProgram prog(std::int64_t start, std::int64_t end, std::string title) {
  GuideProgram p;
  p.start = start;
  p.end = end;
  p.title = std::move(title);
  return p;
}

/** Sets TZ for the test so clock formatting is predictable. */
struct UtcTz {
  std::string saved;
  bool had = false;
  UtcTz() {
    if (const char* tz = std::getenv("TZ")) {
      saved = tz;
      had = true;
    }
    setenv("TZ", "UTC", 1);
    tzset();
  }
  ~UtcTz() {
    if (had) {
      setenv("TZ", saved.c_str(), 1);
    } else {
      unsetenv("TZ");
    }
    tzset();
  }
};

}  // namespace

TEST_CASE("parse_stream_url recognises HDHomeRun streams", "[guide]") {
  auto ref = tv::parse_stream_url("http://192.168.1.27:5004/auto/v2.1");
  REQUIRE(ref);
  REQUIRE(ref->device_base == "http://192.168.1.27");
  REQUIRE(ref->guide_number == "2.1");

  ref = tv::parse_stream_url("http://hdhr.local:5004/tuner1/v44?transcode=mobile");
  REQUIRE(ref);
  REQUIRE(ref->device_base == "http://hdhr.local");
  REQUIRE(ref->guide_number == "44");

  ref = tv::parse_stream_url("HTTP://10.0.0.2/auto/v7.10");
  REQUIRE(ref);
  REQUIRE(ref->device_base == "http://10.0.0.2");
  REQUIRE(ref->guide_number == "7.10");

  REQUIRE_FALSE(tv::parse_stream_url("https://cdn.example/live/stream.m3u8"));
  REQUIRE_FALSE(tv::parse_stream_url("http://h/auto/vabc"));
  REQUIRE_FALSE(tv::parse_stream_url("http://h/auto/v2."));
  REQUIRE_FALSE(tv::parse_stream_url("http://h/tunerX/v2.1"));
  REQUIRE_FALSE(tv::parse_stream_url("http://u:p@h/auto/v2.1"));
  REQUIRE_FALSE(tv::parse_stream_url("rtsp://h/auto/v2.1"));
  REQUIRE_FALSE(tv::parse_stream_url("not a url"));
}

TEST_CASE("parse_guide keeps valid programs sorted", "[guide]") {
  const json payload = json::parse(R"([
    {"GuideNumber": "2.1", "GuideName": "WGBHDT", "Guide": [
      {"StartTime": 200, "EndTime": 300, "Title": "Later"},
      {"StartTime": 100, "EndTime": 200, "Title": "First",
       "EpisodeTitle": "Pilot", "Synopsis": "It begins."},
      {"StartTime": 300, "EndTime": 300, "Title": "Zero length"},
      {"StartTime": 400, "EndTime": 500},
      {"StartTime": "x", "EndTime": 500, "Title": "Bad time"},
      "junk"
    ]},
    {"GuideNumber": "4.1", "Guide": []},
    {"GuideName": "No number", "Guide": [{"StartTime": 1, "EndTime": 2, "Title": "t"}]},
    42
  ])");
  const auto guide = tv::parse_guide(payload);
  REQUIRE(guide.size() == 1);
  const auto& list = guide.at("2.1");
  REQUIRE(list.size() == 2);
  REQUIRE(list[0].title == "First");
  REQUIRE(list[0].episode_title == "Pilot");
  REQUIRE(list[0].synopsis == "It begins.");
  REQUIRE(list[1].title == "Later");

  REQUIRE_THROWS_AS(tv::parse_guide(json::object()), tv::HdhrError);
}

TEST_CASE("now_next picks the airing and following programs", "[guide]") {
  const std::vector<GuideProgram> list = {prog(100, 200, "A"), prog(200, 300, "B"),
                                          prog(400, 500, "C")};
  auto at = tv::now_next(list, 100);
  REQUIRE(at.now->title == "A");
  REQUIRE(at.next->title == "B");

  at = tv::now_next(list, 250);
  REQUIRE(at.now->title == "B");
  REQUIRE(at.next->title == "C");

  at = tv::now_next(list, 350);  // gap
  REQUIRE_FALSE(at.now);
  REQUIRE(at.next->title == "C");

  at = tv::now_next(list, 500);
  REQUIRE(at.empty());

  REQUIRE(tv::now_next({}, 0).empty());
}

TEST_CASE("guide text formatting", "[guide]") {
  UtcTz utc;
  REQUIRE(tv::format_clock(20 * 3600) == "8:00 PM");
  REQUIRE(tv::format_clock(9 * 3600 + 5 * 60) == "9:05 AM");

  tv::NowNext info;
  REQUIRE(tv::format_now_line(info).empty());
  REQUIRE(tv::format_guide_tooltip(info).empty());

  info.next = prog(21 * 3600, 22 * 3600, "Late Show");
  REQUIRE(tv::format_now_line(info) == "Next: Late Show at 9:00 PM");

  info.now = prog(20 * 3600, 21 * 3600, "News");
  info.now->episode_title = "Tuesday";
  info.now->synopsis = "Headlines.";
  REQUIRE(tv::format_now_line(info) == "News · until 9:00 PM");
  REQUIRE(tv::format_guide_tooltip(info) ==
          "Now: News (8:00 PM–9:00 PM)\nTuesday\nHeadlines.\n\n"
          "Next: Late Show at 9:00 PM");
}

TEST_CASE("fetch_guide authorises with the device's DeviceAuth", "[guide]") {
  std::vector<std::string> requested;
  const auto guide = tv::fetch_guide(
      "http://192.168.1.27", 5.0, [&](const std::string& url, double) -> json {
        requested.push_back(url);
        if (url == "http://192.168.1.27/discover.json") {
          return {{"DeviceAuth", "a+b/c=="}, {"DeviceID", "10973760"}};
        }
        return json::parse(
            R"([{"GuideNumber":"2.1","Guide":[{"StartTime":1,"EndTime":2,"Title":"T"}]}])");
      });
  REQUIRE(requested.size() == 2);
  REQUIRE(requested[1] ==
          "https://api.hdhomerun.com/api/guide.php?DeviceAuth=a%2Bb%2Fc%3D%3D");
  REQUIRE(guide.at("2.1").front().title == "T");
}

TEST_CASE("fetch_guide fails without DeviceAuth", "[guide]") {
  REQUIRE_THROWS_AS(
      tv::fetch_guide("http://h", 5.0,
                      [](const std::string&, double) -> json {
                        return {{"DeviceID", "1"}};
                      }),
      tv::HdhrError);
}

TEST_CASE("guide request URL is redacted in logs", "[guide][redact]") {
  std::ostringstream out;
  auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(out);
  tv::log::Config config;
  config.file_enabled = false;
  config.console = false;
  config.levels.global = tv::log::Level::trace;
  config.extra_sink = sink;
  tv::log::init(config);
  // What http_get_json logs for the guide request.
  TV_LOG_DEBUG("net", "GET {} (timeout {}s)",
               std::string(tv::kHdhrGuideUrl) + "?DeviceAuth=SECRETAUTHCODE", 8);
  tv::log::flush();
  tv::log::shutdown();
  REQUIRE(out.str().find("SECRETAUTHCODE") == std::string::npos);
  REQUIRE(out.str().find("guide.php?DeviceAuth=***") != std::string::npos);
}

TEST_CASE("guide_is_current only while saved listings cover now", "[guide][cache]") {
  const std::int64_t h = 3600;
  tv::GuideByNumber guide;
  guide["2.1"] = {prog(0, 2 * h, "A"), prog(2 * h, 5 * h, "B")};
  guide["4.1"] = {prog(0, 4 * h, "C")};  // runs out first
  REQUIRE(tv::coverage_end(guide) == 4 * h);
  REQUIRE(tv::coverage_end({}) == 0);

  REQUIRE(tv::guide_is_current(guide, 0));
  REQUIRE(tv::guide_is_current(guide, 3 * h));
  // Within the refresh margin of the earliest channel running out.
  REQUIRE_FALSE(tv::guide_is_current(guide, 4 * h - tv::kGuideRefreshMargin));
  REQUIRE_FALSE(tv::guide_is_current(guide, 6 * h));  // app started after the listings
  REQUIRE_FALSE(tv::guide_is_current(guide, -60));    // before them (clock moved back)
  REQUIRE_FALSE(tv::guide_is_current({}, 0));
}

TEST_CASE("prune_guide drops finished programs and empty channels", "[guide][cache]") {
  tv::GuideByNumber guide;
  guide["2.1"] = {prog(0, 100, "A"), prog(100, 200, "B")};
  guide["4.1"] = {prog(0, 100, "C")};
  tv::prune_guide(guide, 100);
  REQUIRE(guide.size() == 1);
  REQUIRE(guide.at("2.1").size() == 1);
  REQUIRE(guide.at("2.1")[0].title == "B");
}

TEST_CASE("guide cache round-trips without credentials", "[guide][cache]") {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "tv-cpp-test-guide-cache";
  fs::remove_all(dir);
  const fs::path file = dir / "sub" / "guide.json";

  tv::GuideByDevice guides;
  auto p = prog(100, 200, "News");
  p.episode_title = "Tuesday";
  p.synopsis = "Headlines.";
  guides["http://192.168.1.27"]["2.1"] = {prog(200, 300, "Later"), p};
  tv::save_guide_cache(file, guides);

  const auto perms = fs::status(file).permissions();
  REQUIRE((perms & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
  std::ifstream in(file);
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  REQUIRE(text.find("DeviceAuth") == std::string::npos);

  const auto loaded = tv::load_guide_cache(file);
  const auto& list = loaded.at("http://192.168.1.27").at("2.1");
  REQUIRE(list.size() == 2);
  REQUIRE(list[0].title == "News");  // sorted on load
  REQUIRE(list[0].episode_title == "Tuesday");
  REQUIRE(list[0].synopsis == "Headlines.");
  REQUIRE(list[1].start == 200);

  // Missing, damaged and foreign files load as empty.
  REQUIRE(tv::load_guide_cache(dir / "missing.json").empty());
  { std::ofstream(dir / "bad.json") << "{not json"; }
  REQUIRE(tv::load_guide_cache(dir / "bad.json").empty());
  { std::ofstream(dir / "old.json") << R"({"version": 99, "devices": {}})"; }
  REQUIRE(tv::load_guide_cache(dir / "old.json").empty());
  fs::remove_all(dir);
}
