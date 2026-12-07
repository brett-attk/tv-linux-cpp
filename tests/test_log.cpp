#include "infra/log.hpp"
#include "infra/log_bridges.hpp"

#include <filesystem>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <spdlog/sinks/ostream_sink.h>

namespace fs = std::filesystem;
namespace tvlog = tv::log;
using tvlog::Level;

namespace {

/** Points logging at an in-memory stream for the lifetime of a test. */
struct Capture {
  std::ostringstream out;
  std::shared_ptr<spdlog::sinks::ostream_sink_mt> sink =
      std::make_shared<spdlog::sinks::ostream_sink_mt>(out);

  explicit Capture(tvlog::LevelSpec levels = {}, std::size_t backtrace = 256) {
    tvlog::Config config;
    config.file_enabled = false;
    config.console = false;
    config.levels = std::move(levels);
    config.backtrace_lines = backtrace;
    config.extra_sink = sink;
    tvlog::init(config);
  }
  ~Capture() { tvlog::shutdown(); }

  std::string text() {
    tvlog::flush();
    return out.str();
  }
};

bool contains(const std::string& haystack, const std::string& needle) {
  return haystack.find(needle) != std::string::npos;
}

struct Argv {
  std::vector<std::string> storage;
  std::vector<char*> ptrs;
  int argc = 0;

  explicit Argv(std::vector<std::string> args) : storage(std::move(args)) {
    for (auto& arg : storage) {
      ptrs.push_back(arg.data());
    }
    ptrs.push_back(nullptr);
    argc = static_cast<int>(storage.size());
  }
  std::vector<std::string> remaining() const {
    return {ptrs.begin(), ptrs.begin() + argc};
  }
};

}  // namespace

TEST_CASE("parse_level accepts names and aliases", "[log]") {
  REQUIRE(tvlog::parse_level("trace") == Level::trace);
  REQUIRE(tvlog::parse_level("DEBUG") == Level::debug);
  REQUIRE(tvlog::parse_level(" info ") == Level::info);
  REQUIRE(tvlog::parse_level("warn") == Level::warn);
  REQUIRE(tvlog::parse_level("warning") == Level::warn);
  REQUIRE(tvlog::parse_level("err") == Level::err);
  REQUIRE(tvlog::parse_level("critical") == Level::critical);
  REQUIRE(tvlog::parse_level("off") == Level::off);
  REQUIRE_FALSE(tvlog::parse_level("loud").has_value());
}

TEST_CASE("parse_level_spec handles global and per-component levels", "[log]") {
  const auto spec = tvlog::parse_level_spec("info, mpv=trace ,hdhr=debug,");
  REQUIRE(spec.global == Level::info);
  REQUIRE(spec.components.size() == 2);
  REQUIRE(spec.components.at("mpv") == Level::trace);
  REQUIRE(spec.components.at("hdhr") == Level::debug);

  REQUIRE(tvlog::parse_level_spec("").empty());
  REQUIRE_THROWS_AS(tvlog::parse_level_spec("loud"), std::invalid_argument);
  REQUIRE_THROWS_AS(tvlog::parse_level_spec("mpv=loud"), std::invalid_argument);
  REQUIRE_THROWS_AS(tvlog::parse_level_spec("=debug"), std::invalid_argument);
}

TEST_CASE("LevelSpec merge lets the overlay win", "[log]") {
  auto base = tvlog::parse_level_spec("warn,mpv=debug,net=info");
  base.merge(tvlog::parse_level_spec("mpv=trace"));
  REQUIRE(base.global == Level::warn);
  REQUIRE(base.components.at("mpv") == Level::trace);
  REQUIRE(base.components.at("net") == Level::info);
  base.merge(tvlog::parse_level_spec("error"));
  REQUIRE(base.global == Level::err);
}

TEST_CASE("consume_cli_args strips logging flags only", "[log]") {
  Argv args({"tv-cpp", "--log-level=debug,mpv=trace", "--gapplication-service",
             "-v", "--log-level", "hdhr=warn", "--", "--log-level=bogus"});
  const auto options = tvlog::consume_cli_args(args.argc, args.ptrs.data());
  REQUIRE(args.remaining() == std::vector<std::string>{
                                  "tv-cpp", "--gapplication-service", "--",
                                  "--log-level=bogus"});
  REQUIRE(args.ptrs[static_cast<size_t>(args.argc)] == nullptr);
  REQUIRE(options.verbose);
  REQUIRE_FALSE(options.error.has_value());
  REQUIRE(options.levels.global == Level::debug);
  REQUIRE(options.levels.components.at("mpv") == Level::trace);
  REQUIRE(options.levels.components.at("hdhr") == Level::warn);
}

TEST_CASE("consume_cli_args reports bad values", "[log]") {
  Argv bad({"tv-cpp", "--log-level=bogus"});
  REQUIRE(tvlog::consume_cli_args(bad.argc, bad.ptrs.data()).error.has_value());
  REQUIRE(bad.argc == 1);

  Argv missing({"tv-cpp", "--log-level"});
  REQUIRE(tvlog::consume_cli_args(missing.argc, missing.ptrs.data())
              .error.has_value());
}

TEST_CASE("per-component levels filter output", "[log]") {
  Capture capture(tvlog::parse_level_spec("info,t-chatty=debug"), 0);
  TV_LOG_DEBUG("t-chatty", "chatty-debug-line");
  TV_LOG_DEBUG("t-quiet", "quiet-debug-line");
  TV_LOG_INFO("t-quiet", "quiet-info-line");
  REQUIRE(tvlog::enabled("t-chatty", Level::debug));
  REQUIRE_FALSE(tvlog::enabled("t-quiet", Level::debug));

  tvlog::set_level("t-quiet", Level::trace);
  TV_LOG_TRACE("t-quiet", "quiet-trace-line");

  const auto text = capture.text();
  REQUIRE(contains(text, "chatty-debug-line"));
  REQUIRE_FALSE(contains(text, "quiet-debug-line"));
  REQUIRE(contains(text, "quiet-info-line"));
  REQUIRE(contains(text, "quiet-trace-line"));
}

TEST_CASE("log lines carry component, level and call site", "[log]") {
  Capture capture;
  TV_LOG_WARN("t-format", "formatted {} {}", 42, "args");
  const auto text = capture.text();
  REQUIRE(contains(text, "[t-format]"));
  REQUIRE(contains(text, "warning"));
  REQUIRE(contains(text, "formatted 42 args"));
  REQUIRE(contains(text, "(test_log.cpp:"));
}

TEST_CASE("suppressed debug lines are written before an error", "[log]") {
  Capture capture(tvlog::parse_level_spec("info"));
  TV_LOG_DEBUG("t-bt", "context-before-error");
  TV_LOG_INFO("t-bt", "visible-info");
  TV_LOG_ERROR("t-bt", "first-error");
  TV_LOG_ERROR("t-bt", "second-error");

  const auto text = capture.text();
  const auto begin = text.find("---- backtrace:");
  const auto context = text.find("context-before-error");
  const auto first = text.find("first-error");
  REQUIRE(begin != std::string::npos);
  REQUIRE(context != std::string::npos);
  REQUIRE(begin < context);
  REQUIRE(context < first);
  // The backtrace is consumed by the first error.
  REQUIRE(text.find("---- backtrace:", begin + 1) == std::string::npos);
}

TEST_CASE("backtrace lines keep the thread that logged them", "[log]") {
  Capture capture(tvlog::parse_level_spec("info"));
  std::thread worker([] {
    tvlog::set_thread_name("t-worker");
    TV_LOG_DEBUG("t-thread", "debug-from-worker");
  });
  worker.join();
  tvlog::set_thread_name("t-main");
  TV_LOG_ERROR("t-thread", "error-from-main");

  const auto text = capture.text();
  const auto line_start = text.rfind('\n', text.find("debug-from-worker"));
  const auto line = text.substr(line_start + 1,
                                text.find('\n', line_start + 1) - line_start);
  REQUIRE(contains(line, "t-worker"));
  REQUIRE_FALSE(contains(line, "t-main"));
}

TEST_CASE("messages logged before init are kept", "[log]") {
  tvlog::shutdown();
  TV_LOG_INFO("t-early", "logged-before-init");
  Capture capture;
  REQUIRE(contains(capture.text(), "logged-before-init"));
}

TEST_CASE("log file rotates at the size limit", "[log]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-log-rotate";
  fs::remove_all(tmp);
  {
    tvlog::Config config;
    config.file = tmp / "tv-cpp.log";
    config.console = false;
    config.max_file_bytes = 2048;
    config.max_files = 2;
    tvlog::init(config);
    REQUIRE(tvlog::file_path() == tmp / "tv-cpp.log");
    for (int i = 0; i < 200; ++i) {
      TV_LOG_INFO("t-rotate", "rotation filler line number {:04}", i);
    }
    tvlog::shutdown();
  }
  REQUIRE(fs::exists(tmp / "tv-cpp.log"));
  REQUIRE(fs::exists(tmp / "tv-cpp.1.log"));
  REQUIRE(fs::exists(tmp / "tv-cpp.2.log"));
  REQUIRE_FALSE(fs::exists(tmp / "tv-cpp.3.log"));
  REQUIRE(fs::file_size(tmp / "tv-cpp.1.log") <= 2048);
  for (const char* name : {"tv-cpp.log", "tv-cpp.1.log"}) {
    const auto perms = fs::status(tmp / name).permissions();
    REQUIRE((perms & (fs::perms::group_all | fs::perms::others_all)) ==
            fs::perms::none);
  }
  fs::remove_all(tmp);
}

TEST_CASE("describe includes the exception type", "[log]") {
  const std::runtime_error error("disk on fire");
  const auto text = tvlog::describe(error);
  REQUIRE(contains(text, "disk on fire"));
  REQUIRE(contains(text, "std::runtime_error"));
}

TEST_CASE("mpv levels map both ways", "[log]") {
  REQUIRE(tvlog::level_from_mpv("fatal") == Level::critical);
  REQUIRE(tvlog::level_from_mpv("error") == Level::err);
  REQUIRE(tvlog::level_from_mpv("warn") == Level::warn);
  REQUIRE(tvlog::level_from_mpv("info") == Level::info);
  REQUIRE(tvlog::level_from_mpv("status") == Level::debug);
  REQUIRE(tvlog::level_from_mpv("v") == Level::debug);
  REQUIRE(tvlog::level_from_mpv("debug") == Level::trace);
  REQUIRE(tvlog::level_from_mpv("trace") == Level::trace);

  REQUIRE(std::string(tvlog::mpv_request_level(Level::trace)) == "trace");
  REQUIRE(std::string(tvlog::mpv_request_level(Level::debug)) == "v");
  REQUIRE(std::string(tvlog::mpv_request_level(Level::info)) == "info");
  REQUIRE(std::string(tvlog::mpv_request_level(Level::warn)) == "warn");
  REQUIRE(std::string(tvlog::mpv_request_level(Level::err)) == "error");
  REQUIRE(std::string(tvlog::mpv_request_level(Level::off)) == "no");
}

TEST_CASE("glib levels map to ours", "[log]") {
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelError) == Level::critical);
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelCritical) == Level::err);
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelWarning) == Level::warn);
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelMessage) == Level::info);
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelInfo) == Level::debug);
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelDebug) == Level::debug);
  // Fatal flag bits ride along with the level bit.
  REQUIRE(tvlog::level_from_glib(tvlog::kGlibLevelWarning | 1u) == Level::warn);
}

TEST_CASE("redact masks credentials in URLs", "[log][redact]") {
  using tvlog::redact;
  // userinfo
  REQUIRE(redact("GET http://admin:hunter2@10.0.0.5/lineup.json (timeout 5s)") ==
          "GET http://***@10.0.0.5/lineup.json (timeout 5s)");
  REQUIRE(redact("rtsp://user@cam.local:554/stream") ==
          "rtsp://***@cam.local:554/stream");
  // query values; bare flags kept
  REQUIRE(redact("https://tv.example/play.m3u8?token=abc123&ch=5&tuning") ==
          "https://tv.example/play.m3u8?token=***&ch=***&tuning");
  REQUIRE(redact("http://h/get.php?username=bob&password=pw&type=m3u") ==
          "http://h/get.php?username=***&password=***&type=***");
  // fragment
  REQUIRE(redact("https://h/p#access_token=xyz") == "https://h/p#***");
  // Xtream-style path credentials
  REQUIRE(redact("http://iptv.example:8080/live/bob/s3cret/1234.ts") ==
          "http://iptv.example:8080/live/***/***/1234.ts");
  REQUIRE(redact("http://iptv.example/timeshift/bob/s3cret/60/2026-01-01/7.ts") ==
          "http://iptv.example/timeshift/***/***/60/2026-01-01/7.ts");
  // ordinary URLs and text are untouched
  REQUIRE(redact("Fetched 12 channel(s) from http://192.168.1.50/lineup.json") ==
          "Fetched 12 channel(s) from http://192.168.1.50/lineup.json");
  REQUIRE(redact("http://192.168.1.50:5004/auto/v5.1") ==
          "http://192.168.1.50:5004/auto/v5.1");
  REQUIRE(redact("ratio 16:9, path a://b") == "ratio 16:9, path a://b");
  // several URLs in one message, quoted
  REQUIRE(redact("'http://a:b@x/' -> \"http://y/?k=v\"") ==
          "'http://***@x/' -> \"http://y/?k=***\"");
}

TEST_CASE("redact masks credential headers", "[log][redact]") {
  using tvlog::redact;
  REQUIRE(redact("> Authorization: Basic YWRtaW46aHVudGVyMg==") ==
          "> Authorization: ***");
  REQUIRE(redact("> proxy-authorization:Bearer t0k") ==
          "> proxy-authorization:***");
  REQUIRE(redact("< Set-Cookie: sid=abc; Path=/\n> Cookie: sid=abc") ==
          "< Set-Cookie: ***\n> Cookie: ***");
  REQUIRE(redact("> Accept: application/json") == "> Accept: application/json");
  REQUIRE(redact("cookie jar is empty") == "cookie jar is empty");
}

TEST_CASE("logged messages are redacted everywhere", "[log][redact]") {
  Capture cap({Level::info, {}});
  TV_LOG_DEBUG("net", "GET {}", "http://u:SECRET-A@h/x?token=SECRET-B");
  TV_LOG_INFO("libmpv", "cplayer: Playing: {}", "http://h/live/bob/SECRET-C/1.ts");
  TV_LOG_ERROR("net", "failed {}", "http://u:SECRET-D@h/");
  const std::string text = cap.text();
  // The debug line only reaches the output through the error backtrace.
  REQUIRE(contains(text, "GET http://***@h/x?token=***"));
  REQUIRE(contains(text, "Playing: http://h/live/***/***/1.ts"));
  REQUIRE(contains(text, "failed http://***@h/"));
  REQUIRE_FALSE(contains(text, "SECRET"));
}

TEST_CASE("messages logged before init are redacted", "[log][redact]") {
  tvlog::shutdown();
  TV_LOG_WARN("app", "early http://u:early-secret@h/");
  Capture cap;
  REQUIRE_FALSE(contains(cap.text(), "early-secret"));
  REQUIRE(contains(cap.text(), "early http://***@h/"));
}

TEST_CASE("redact masks scheme-less credentials", "[log][redact]") {
  using tvlog::redact;
  // curl's request line at TRACE level
  REQUIRE(redact("> GET /api/guide.php?DeviceAuth=AbC123xyz HTTP/1.1") ==
          "> GET /api/guide.php?DeviceAuth=*** HTTP/1.1");
  REQUIRE(redact("GET /x?a=1&tuning HTTP/1.1") == "GET /x?a=***&tuning HTTP/1.1");
  // user input without http://
  REQUIRE(redact("Fetching HDHomeRun lineup for admin:hunter2@192.168.1.27") ==
          "Fetching HDHomeRun lineup for ***@192.168.1.27");
  REQUIRE(redact("Import: fetching lineup from 'bob:pw@hdhr.local/x'") ==
          "Import: fetching lineup from '***@hdhr.local/x'");
  // credential-like keys in free text and JSON fragments
  REQUIRE(redact(R"(parse error near {"DeviceAuth": "Zm9vYmFy", "DeviceID": "1"})") ==
          R"(parse error near {"DeviceAuth": "***", "DeviceID": "1"})");
  REQUIRE(redact("login failed: password=hunter2 token: abc.def") ==
          "login failed: password=*** token: ***");
  REQUIRE(redact("api_key='k-123'; secret = s3") == "api_key='***'; secret = ***");
}

TEST_CASE("redact leaves ordinary messages alone", "[log][redact]") {
  using tvlog::redact;
  for (const std::string text : {
           "Signal 85% · Quality 79% (last scan)",
           "Mail me at bob@example.com",
           "Is it working? yes",
           "tokens: 5, authority: local",
           "Authorization header missing",
           "set volume=80 (gen 3)",
           "Failed to load settings from /home/u/.config/tv-cpp/settings.json: oops",
           "mpv event: end-file (eof)",
       }) {
    REQUIRE(redact(text) == text);
  }
}
