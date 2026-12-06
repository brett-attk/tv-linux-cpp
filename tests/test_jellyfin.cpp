#include "model/jellyfin.hpp"
#include "test_support.hpp"

#include <fstream>
#include <thread>

#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

using json = nlohmann::json;
using tv::HttpRequest;
using tv::JellyfinClient;
using tv::JellyfinError;

namespace {

tv::JellyfinAuth signed_in_auth() {
  tv::JellyfinAuth auth;
  auth.server_url = "http://jf.local:8096";
  auth.user_id = "u1";
  auth.user_name = "brett";
  auth.device_id = "dev1";
  auth.access_token = "tok-SECRET";
  return auth;
}

}  // namespace

TEST_CASE("normalize_jellyfin_url fills in the scheme and default port", "[jellyfin]") {
  REQUIRE(tv::normalize_jellyfin_url("192.168.1.40") == "http://192.168.1.40:8096");
  REQUIRE(tv::normalize_jellyfin_url(" 192.168.1.40:9000/ ") == "http://192.168.1.40:9000");
  REQUIRE(tv::normalize_jellyfin_url("https://media.example.com/jellyfin/web/index.html") ==
          "https://media.example.com/jellyfin");
  REQUIRE(tv::normalize_jellyfin_url("HTTP://Host:8096/web/#/home") == "http://Host:8096");
  REQUIRE_THROWS_AS(tv::normalize_jellyfin_url(""), JellyfinError);
  REQUIRE_THROWS_AS(tv::normalize_jellyfin_url("ftp://x"), JellyfinError);
  REQUIRE_THROWS_AS(tv::normalize_jellyfin_url("http://user:pw@x"), JellyfinError);
}

TEST_CASE("jellyfin_auth_value builds the MediaBrowser header", "[jellyfin]") {
  const auto value = tv::jellyfin_auth_value("dev\"1", "tok");
  REQUIRE(value.rfind("MediaBrowser Client=\"Bun-Bun TV\", Device=\"", 0) == 0);
  REQUIRE(value.find("DeviceId=\"dev1\"") != std::string::npos);
  REQUIRE(value.find(", Token=\"tok\"") != std::string::npos);
  REQUIRE(tv::jellyfin_auth_value("d").find("Token") == std::string::npos);
  REQUIRE(tv::new_jellyfin_device_id().size() == 32);
  REQUIRE(tv::new_jellyfin_device_id() != tv::new_jellyfin_device_id());
}

TEST_CASE("parse_jellyfin_items reads episodes and movies", "[jellyfin]") {
  const auto items = tv::parse_jellyfin_items(json::parse(R"({"Items":[
    {"Id":"e1","Name":"The Contest","Type":"Episode","SeriesName":"Seinfeld","SeriesId":"s1",
     "ParentIndexNumber":4,"IndexNumber":11,"RunTimeTicks":13800000000,"Overview":"Bet."},
    {"Id":"m1","Name":"Alien","Type":"Movie","ProductionYear":1979,"RunTimeTicks":70000000000},
    {"Id":"e2","Type":"Episode","LocationType":"Virtual"},
    {"Name":"no id"}, 42,
    {"Id":"s1","Name":"Seinfeld","Type":"Series","RecursiveItemCount":180}
  ]})"));
  REQUIRE(items.size() == 3);
  REQUIRE(items[0].runtime == 1380);
  REQUIRE(items[0].display_title() == "Seinfeld S4E11 · The Contest");
  REQUIRE(items[1].display_title() == "Alien (1979)");
  REQUIRE(items[1].runtime == 7000);
  REQUIRE(items[2].recursive_count == 180);
  REQUIRE(items[2].child_count == 0);  // not sent
  REQUIRE(items[2].runtime == 0);
  REQUIRE(tv::parse_jellyfin_items(json::object()).empty());
}

TEST_CASE("sign_in posts credentials and keeps only the token", "[jellyfin]") {
  std::vector<HttpRequest> seen;
  auto transport = [&](const HttpRequest& r) -> json {
    seen.push_back(r);
    if (r.url.find("AuthenticateByName") != std::string::npos) {
      return json::parse(R"({"AccessToken":"tok-SECRET","User":{"Id":"u1","Name":"brett"}})");
    }
    return json{{"ServerName", "Living Room"}};
  };
  const auto auth = JellyfinClient::sign_in("192.168.1.40", " brett ", "hunter2", "dev1",
                                            transport);
  REQUIRE(auth.server_url == "http://192.168.1.40:8096");
  REQUIRE(auth.access_token == "tok-SECRET");
  REQUIRE(auth.user_id == "u1");
  REQUIRE(auth.server_name == "Living Room");
  REQUIRE(seen.at(0).method == "POST");
  REQUIRE(json::parse(*seen[0].body) == json{{"Username", "brett"}, {"Pw", "hunter2"}});
  REQUIRE(seen[0].headers.at(0).find("DeviceId=\"dev1\"") != std::string::npos);
  REQUIRE(seen.at(1).url == "http://192.168.1.40:8096/System/Info/Public");
}

TEST_CASE("sign_in reports wrong credentials as unauthorized", "[jellyfin]") {
  auto transport = [](const HttpRequest& r) -> json {
    throw tv::HdhrError("Jellyfin returned HTTP 401.", false, r.url, 401);
  };
  try {
    JellyfinClient::sign_in("jf", "u", "p", "", transport);
    FAIL("expected JellyfinError");
  } catch (const JellyfinError& exc) {
    REQUIRE(exc.unauthorized());
    REQUIRE(std::string(exc.what()).find("username and password") != std::string::npos);
  }
  auto offline = [](const HttpRequest& r) -> json {
    throw tv::HdhrError("Connection refused by the Jellyfin server.", true, r.url);
  };
  try {
    JellyfinClient::sign_in("jf", "u", "p", "", offline);
    FAIL("expected JellyfinError");
  } catch (const JellyfinError& exc) {
    REQUIRE(exc.connectivity());
    REQUIRE_FALSE(exc.unauthorized());
  }
}

TEST_CASE("JellyfinClient browses with the token in a header only", "[jellyfin]") {
  std::vector<HttpRequest> seen;
  JellyfinClient client(signed_in_auth(), [&](const HttpRequest& r) -> json {
    seen.push_back(r);
    if (r.url.find("/Shows/") != std::string::npos) {
      return json::parse(R"({"Items":[
        {"Id":"b","Type":"Episode","ParentIndexNumber":1,"IndexNumber":2,"RunTimeTicks":1},
        {"Id":"sp","Type":"Episode","ParentIndexNumber":0,"IndexNumber":1,"RunTimeTicks":1},
        {"Id":"a","Type":"Episode","ParentIndexNumber":1,"IndexNumber":1,"RunTimeTicks":1}]})");
    }
    if (r.url.find("/Genres") != std::string::npos) {
      return json::parse(R"({"Items":[{"Id":"g","Name":"Comedy"}]})");
    }
    return json::parse(R"({"Items":[]})");
  });
  REQUIRE(client.movie_genres() == std::vector<std::string>{"Comedy"});
  REQUIRE(seen.back().url.find("IncludeItemTypes=Movie&") != std::string::npos);
  client.series("Sci-Fi & Fantasy");
  REQUIRE(seen.back().url.find("Genres=Sci-Fi%20%26%20Fantasy") != std::string::npos);
  REQUIRE(seen.back().url.find("IncludeItemTypes=Series") != std::string::npos);
  // Jellyfin only sends a series' episode count (RecursiveItemCount) with user data on.
  REQUIRE(seen.back().url.find("RecursiveItemCount") != std::string::npos);
  REQUIRE(seen.back().url.find("EnableUserData=false") == std::string::npos);
  const auto eps = client.episodes("s1");
  REQUIRE(eps.size() == 2);
  REQUIRE(eps[0].id == "a");
  REQUIRE(eps[1].id == "b");
  for (const auto& r : seen) {
    REQUIRE(r.url.find("tok-SECRET") == std::string::npos);
    REQUIRE(r.headers.at(0).find("Token=\"tok-SECRET\"") != std::string::npos);
  }
  REQUIRE(client.stream_url("e 1") == "http://jf.local:8096/Videos/e%201/stream?static=true");
  REQUIRE(client.stream_url("x").find("tok") == std::string::npos);
  REQUIRE(client.stream_headers().at(0).rfind("Authorization: MediaBrowser", 0) == 0);
}

TEST_CASE("JellyfinClient maps 401 to a sign-in-again error", "[jellyfin]") {
  JellyfinClient client(signed_in_auth(), [](const HttpRequest& r) -> json {
    throw tv::HdhrError("x", false, r.url, 401);
  });
  try {
    client.movies();
    FAIL("expected JellyfinError");
  } catch (const JellyfinError& exc) {
    REQUIRE(exc.unauthorized());
  }
  JellyfinClient anonymous(tv::JellyfinAuth{}, [](const HttpRequest&) -> json { return {}; });
  REQUIRE_THROWS_AS(anonymous.movie_genres(), JellyfinError);
}

TEST_CASE("Jellyfin auth file round-trips owner-only", "[jellyfin]") {
  test::TempDir dir("tv-jellyfin-auth");
  const auto path = dir.path() / "jellyfin.json";
  REQUIRE_FALSE(tv::load_jellyfin_auth(path).signed_in());
  tv::save_jellyfin_auth(signed_in_auth(), path);
  struct stat st {};
  REQUIRE(::stat(path.c_str(), &st) == 0);
  REQUIRE((st.st_mode & 0777) == 0600);
  const auto loaded = tv::load_jellyfin_auth(path);
  REQUIRE(loaded.signed_in());
  REQUIRE(loaded.access_token == "tok-SECRET");
  REQUIRE(loaded.device_id == "dev1");
  {
    std::ofstream(path) << "[1,2]";
  }
  REQUIRE_FALSE(tv::load_jellyfin_auth(path).signed_in());
}

TEST_CASE("Jellyfin credentials never reach the log", "[jellyfin][log]") {
  REQUIRE(tv::log::redact(R"({"Username":"brett","Pw":"hunter2"})").find("hunter2") ==
          std::string::npos);
  REQUIRE(tv::log::redact(R"({"AccessToken":"abc123","User":{}})").find("abc123") ==
          std::string::npos);
  REQUIRE(tv::log::redact("Authorization: MediaBrowser Client=\"x\", Token=\"abc123\"")
              .find("abc123") == std::string::npos);
  REQUIRE(tv::log::redact("X-Emby-Token: abc123").find("abc123") == std::string::npos);
  REQUIRE(tv::log::redact("Token=\"abc123\"").find("abc123") == std::string::npos);
}

TEST_CASE("Jellyfin discovery replies are parsed and collected", "[jellyfin]") {
  const auto server = tv::parse_jellyfin_discover_reply(
      R"({"Address":"http://192.168.1.40:8096/","Id":"abc","Name":"Living Room"})");
  REQUIRE(server);
  REQUIRE(server->address == "http://192.168.1.40:8096");
  REQUIRE(server->label() == "Living Room · http://192.168.1.40:8096");
  REQUIRE_FALSE(tv::parse_jellyfin_discover_reply("hello"));
  REQUIRE_FALSE(tv::parse_jellyfin_discover_reply(R"({"Name":"x"})"));

  // A local responder on 127.0.0.1 answers the broadcast request.
  const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  socklen_t len = sizeof(addr);
  ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  const auto port = ntohs(addr.sin_port);
  std::string received;
  std::thread responder([&] {
    char buf[256];
    sockaddr_in from{};
    socklen_t from_len = sizeof(from);
    pollfd pfd{fd, POLLIN, 0};
    if (::poll(&pfd, 1, 2000) <= 0) {
      return;
    }
    const auto n = ::recvfrom(fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from),
                              &from_len);
    received.assign(buf, n > 0 ? static_cast<size_t>(n) : 0);
    const std::string reply = R"({"Address":"http://127.0.0.1:8096","Id":"x","Name":"Test"})";
    ::sendto(fd, reply.data(), reply.size(), 0, reinterpret_cast<sockaddr*>(&from), from_len);
  });
  const auto found = tv::discover_jellyfin_servers({"127.0.0.1"}, port, 0.4);
  responder.join();
  ::close(fd);
  REQUIRE(received == "who is JellyfinServer?");
  REQUIRE(found.size() == 1);
  REQUIRE(found[0].name == "Test");
}

TEST_CASE("http_request_json posts and accepts empty replies when allowed", "[http]") {
  test::LogCapture logs;
  int status = 204;
  test::LocalHttpServer server([&](const std::string&) {
    return "HTTP/1.1 " + std::to_string(status) +
           " X\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  });
  HttpRequest request;
  request.method = "POST";
  request.url = server.base() + "/Sessions/Logout";
  request.headers = {"Authorization: MediaBrowser Token=\"tok-SECRET\""};
  request.body = "{}";
  request.timeout = 2.0;
  request.allow_empty = true;
  REQUIRE(tv::http_request_json(request).is_null());
  REQUIRE(server.paths().back() == "/Sessions/Logout");

  status = 401;
  try {
    tv::http_request_json(request);
    FAIL("expected HdhrError");
  } catch (const tv::HdhrError& exc) {
    REQUIRE(exc.http_status() == 401);
  }
  REQUIRE_FALSE(logs.contains("tok-SECRET"));
}
