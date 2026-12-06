#include "infra/paths.hpp"
#include "model/hdhomerun.hpp"
#include "model/hdhr_guide.hpp"
#include "model/hdhr_signal.hpp"
#include "test_support.hpp"

#include <cstdlib>
#include <string>

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;
using test::LocalHttpServer;

namespace {

/** Message and connectivity flag of the HdhrError thrown by `fn`. */
template <typename Fn>
std::pair<std::string, bool> hdhr_error(Fn fn) {
  try {
    fn();
  } catch (const tv::HdhrError& exc) {
    return {exc.what(), exc.connectivity()};
  }
  return {"(no error)", false};
}

/** A port nothing listens on: bind, read the port, close. */
std::uint16_t closed_port() {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  socklen_t len = sizeof(addr);
  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  ::close(fd);
  return ntohs(addr.sin_port);
}

}  // namespace

TEST_CASE("http_get_json parses a JSON reply and logs safely", "[http]") {
  test::LogCapture logs;
  LocalHttpServer server([](const std::string&) {
    return LocalHttpServer::json(R"({"FriendlyName":"Test","DeviceAuth":"s3cr3t"})");
  });
  const auto data = tv::http_get_json(server.base() + "/discover.json?DeviceAuth=s3cr3t", 2.0);
  REQUIRE(data["FriendlyName"] == "Test");
  REQUIRE(server.paths().front() == "/discover.json?DeviceAuth=s3cr3t");
  REQUIRE(logs.contains("GET " + server.base() + "/discover.json?DeviceAuth=***"));
  REQUIRE_FALSE(logs.contains("s3cr3t"));
}

TEST_CASE("http_get_json maps HTTP failures to readable errors", "[http]") {
  test::LogCapture logs;
  int status = 404;
  std::string body = "{}";
  LocalHttpServer server([&](const std::string&) { return LocalHttpServer::json(body, status); });
  const std::string url = server.base() + "/x.json";

  auto [msg404, conn404] = hdhr_error([&] { tv::http_get_json(url, 2.0); });
  REQUIRE(msg404.find("not found (404)") != std::string::npos);
  REQUIRE_FALSE(conn404);

  status = 503;
  REQUIRE(hdhr_error([&] { tv::http_get_json(url, 2.0); }).first.find("server error (HTTP 503)") !=
          std::string::npos);

  status = 403;
  REQUIRE(hdhr_error([&] { tv::http_get_json(url, 2.0); }).first == "HDHomeRun returned HTTP 403.");

  status = 200;
  body = "  \n";
  REQUIRE(hdhr_error([&] { tv::http_get_json(url, 2.0); }).first ==
          "HDHomeRun returned an empty response.");

  body = "{not json";
  REQUIRE(hdhr_error([&] { tv::http_get_json(url, 2.0); }).first ==
          "HDHomeRun returned invalid JSON.");
  REQUIRE(logs.contains("Invalid JSON from"));
}

TEST_CASE("http_get_json refuses oversized replies", "[http]") {
  LocalHttpServer server([](const std::string&) {
    return LocalHttpServer::json(std::string(tv::kHdhrMaxResponseBytes + 10, ' '));
  });
  REQUIRE(hdhr_error([&] { tv::http_get_json(server.base() + "/big.json", 5.0); }).first ==
          "HDHomeRun response was too large to process.");
}

TEST_CASE("http_get_json reports connectivity problems", "[http]") {
  test::LogCapture logs;
  auto [refused, refused_conn] = hdhr_error([&] {
    tv::http_get_json("http://127.0.0.1:" + std::to_string(closed_port()) + "/x.json", 2.0);
  });
  REQUIRE(refused.find("Connection refused") != std::string::npos);
  REQUIRE(refused_conn);

  LocalHttpServer slow([](const std::string&) { return LocalHttpServer::json("{}"); }, 1500ms);
  const auto started = std::chrono::steady_clock::now();
  auto [timeout, timeout_conn] =
      hdhr_error([&] { tv::http_get_json(slow.base() + "/slow.json", 0.3); });
  REQUIRE(timeout.find("Timed out") != std::string::npos);
  REQUIRE(timeout_conn);
  REQUIRE(std::chrono::steady_clock::now() - started < 1400ms);  // honours the timeout

  auto [dns, dns_conn] = hdhr_error([&] { tv::http_get_json("http://no-such-host.invalid/x", 2.0); });
  REQUIRE(dns_conn);
  REQUIRE(logs.contains("(http://no-such-host.invalid/x)"));
}

TEST_CASE("http_get_json rejects non-http URLs before connecting", "[http]") {
  REQUIRE_THROWS_AS(tv::http_get_json("file:///etc/passwd", 1.0), tv::HdhrError);
  REQUIRE_THROWS_AS(tv::http_get_json("ftp://h/x", 1.0), tv::HdhrError);
}

TEST_CASE("fetch_lineup works end to end against a device", "[http]") {
  LocalHttpServer* self = nullptr;
  LocalHttpServer server([&](const std::string& path) {
    if (path == "/discover.json") {
      return LocalHttpServer::json(R"({"LineupURL":")" + self->base() + R"(/lineup.json"})");
    }
    if (path == "/lineup.json") {
      return LocalHttpServer::json(
          R"([{"GuideNumber":"2.1","GuideName":"WGBH","URL":"http://h:5004/auto/v2.1",)"
          R"("SignalStrength":85,"SignalQuality":79}])");
    }
    return LocalHttpServer::json("{}", 404);
  });
  self = &server;

  const auto channels = tv::fetch_lineup(server.base());
  REQUIRE(channels.size() == 1);
  REQUIRE(channels[0].display_name() == "2.1  WGBH");
  REQUIRE(channels[0].signal_quality == 79);

  // Same data through the signal helper, and a direct lineup URL.
  REQUIRE(tv::fetch_scan_signals(server.base()).at("2.1").strength == 85);
  REQUIRE(tv::fetch_lineup(server.base() + "/lineup.json").size() == 1);
}

TEST_CASE("fetch_lineup explains an empty lineup", "[http]") {
  LocalHttpServer server([](const std::string& path) {
    return path == "/lineup.json" ? LocalHttpServer::json("[]")
                                  : LocalHttpServer::json("{}", 404);
  });
  REQUIRE(hdhr_error([&] { tv::fetch_lineup(server.base()); }).first.find("No channels found") !=
          std::string::npos);
}

TEST_CASE("fetch_lineup falls back to lineup.json and reports bad input", "[http]") {
  LocalHttpServer server([](const std::string& path) {
    if (path == "/discover.json") {
      return LocalHttpServer::json(R"(["not an object"])");
    }
    return LocalHttpServer::json(R"([{"GuideNumber":"5.1","URL":"http://h/auto/v5.1"}])");
  });
  REQUIRE(tv::fetch_lineup(server.base()).size() == 1);
  REQUIRE_THROWS_AS(tv::fetch_lineup("ftp://h/lineup.json"), tv::HdhrError);
}

TEST_CASE("fetch_live_signals reads a real status.json", "[http]") {
  LocalHttpServer server([](const std::string&) {
    return LocalHttpServer::json(
        R"([{"Resource":"tuner0","VctNumber":"5.3","SignalStrengthPercent":100,)"
        R"("SignalQualityPercent":97},{"Resource":"tuner1"}])");
  });
  const auto live = tv::fetch_live_signals(server.base());
  REQUIRE(live.size() == 1);
  REQUIRE(live.at("5.3").quality == 97);
}

TEST_CASE("app paths follow XDG variables", "[paths]") {
  struct Env {
    const char* name;
    std::string saved;
    bool had;
  };
  std::vector<Env> envs;
  for (const char* name : {"XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME", "HOME"}) {
    const char* value = std::getenv(name);
    envs.push_back({name, value ? value : "", value != nullptr});
  }
  setenv("XDG_CONFIG_HOME", "/x/config", 1);
  setenv("XDG_STATE_HOME", "/x/state", 1);
  setenv("XDG_CACHE_HOME", "/x/cache", 1);
  REQUIRE(tv::Paths::channels_file() == "/x/config/tv-cpp/channels.json");
  REQUIRE(tv::Paths::settings_file() == "/x/config/tv-cpp/settings.json");
  REQUIRE(tv::Paths::log_file() == "/x/state/tv-cpp/tv-cpp.log");
  REQUIRE(tv::Paths::legacy_error_log_file() == "/x/state/tv-cpp/error.log");
  REQUIRE(tv::Paths::guide_cache_file() == "/x/cache/tv-cpp/guide.json");

  setenv("XDG_CACHE_HOME", "", 1);  // empty means unset
  unsetenv("XDG_CONFIG_HOME");
  setenv("HOME", "/home/u", 1);
  REQUIRE(tv::Paths::cache_dir() == "/home/u/.cache/tv-cpp");
  REQUIRE(tv::Paths::config_dir() == "/home/u/.config/tv-cpp");

  for (const auto& env : envs) {
    if (env.had) {
      setenv(env.name, env.saved.c_str(), 1);
    } else {
      unsetenv(env.name);
    }
  }
}
