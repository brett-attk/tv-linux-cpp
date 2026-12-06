#include "model/md5.hpp"
#include "model/navidrome.hpp"
#include "test_support.hpp"

#include <sys/stat.h>

#include <catch2/catch_test_macros.hpp>

using json = nlohmann::json;
using tv::HttpRequest;
using tv::NavidromeClient;
using tv::NavidromeError;

namespace {

tv::NavidromeAuth signed_in_auth() {
  tv::NavidromeAuth auth;
  auth.server_url = "http://nd.local:4533";
  auth.user = "brett";
  auth.salt = "s4lt";
  auth.token = "tok-SECRET";
  return auth;
}

json ok(json body = json::object()) {
  body["status"] = "ok";
  body["version"] = "1.16.1";
  return json{{"subsonic-response", body}};
}

json failed(int code, const std::string& message) {
  return json{{"subsonic-response",
               {{"status", "failed"}, {"error", {{"code", code}, {"message", message}}}}}};
}

/** The value of `key` in a URL's query. */
std::string param(const std::string& url, const std::string& key) {
  const auto q = url.find('?');
  std::string rest = q == std::string::npos ? "" : url.substr(q + 1);
  std::size_t pos = 0;
  while (pos <= rest.size()) {
    const auto amp = rest.find('&', pos);
    const auto part = rest.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
    const auto eq = part.find('=');
    if (eq != std::string::npos && part.substr(0, eq) == key) {
      return part.substr(eq + 1);
    }
    if (amp == std::string::npos) {
      break;
    }
    pos = amp + 1;
  }
  return {};
}

}  // namespace

TEST_CASE("md5_hex matches the RFC 1321 test vectors", "[navidrome][md5]") {
  REQUIRE(tv::md5_hex("") == "d41d8cd98f00b204e9800998ecf8427e");
  REQUIRE(tv::md5_hex("a") == "0cc175b9c0f1b6a831c399e269772661");
  REQUIRE(tv::md5_hex("abc") == "900150983cd24fb0d6963f7d28e17f72");
  REQUIRE(tv::md5_hex("message digest") == "f96b697d7cb7938d525a2f31aaf161d0");
  REQUIRE(tv::md5_hex("abcdefghijklmnopqrstuvwxyz") == "c3fcd3d76192e4007dfb496cca67e13b");
  REQUIRE(tv::md5_hex("12345678901234567890123456789012345678901234567890123456789012345678901234567890") ==
          "57edf4a22be3c955ac49da2e2107b67a");
  // The Subsonic documentation's example: md5("sesame" + "c19b2d").
  REQUIRE(tv::md5_hex("sesamec19b2d") == "26719a1196d2a940705a59634eb18eab");
}

TEST_CASE("normalize_navidrome_url fills in the scheme and default port", "[navidrome]") {
  REQUIRE(tv::normalize_navidrome_url("192.168.1.40") == "http://192.168.1.40:4533");
  REQUIRE(tv::normalize_navidrome_url(" music.local:8080/ ") == "http://music.local:8080");
  REQUIRE(tv::normalize_navidrome_url("https://example.com/navidrome/app/#/album/1") ==
          "https://example.com/navidrome");
  REQUIRE(tv::normalize_navidrome_url("http://h:4533/rest/ping.view?u=x") == "http://h:4533");
  REQUIRE(tv::normalize_navidrome_url("https://h") == "https://h");
  REQUIRE_THROWS_AS(tv::normalize_navidrome_url(""), NavidromeError);
  REQUIRE_THROWS_AS(tv::normalize_navidrome_url("ftp://h"), NavidromeError);
  REQUIRE_THROWS_AS(tv::normalize_navidrome_url("http://u:p@h"), NavidromeError);
}

TEST_CASE("sign-in keeps a salt and token, never the password", "[navidrome]") {
  test::LogCapture logs;
  std::vector<HttpRequest> seen;
  auto transport = [&](const HttpRequest& r) -> json {
    seen.push_back(r);
    return ok({{"type", "navidrome"}, {"serverVersion", "0.55.2"}});
  };
  const auto auth = NavidromeClient::sign_in("nd.local", " brett ", "sesame", transport);
  REQUIRE(auth.server_url == "http://nd.local:4533");
  REQUIRE(auth.user == "brett");
  REQUIRE(auth.server_name == "Navidrome 0.55.2");
  REQUIRE(auth.salt.size() == 16);
  REQUIRE(auth.token == tv::md5_hex("sesame" + auth.salt));
  REQUIRE(seen.size() == 1);
  REQUIRE(seen[0].url.rfind("http://nd.local:4533/rest/ping.view?", 0) == 0);
  REQUIRE(param(seen[0].url, "u") == "brett");
  REQUIRE(param(seen[0].url, "t") == auth.token);
  REQUIRE(param(seen[0].url, "s") == auth.salt);
  REQUIRE(param(seen[0].url, "f") == "json");
  REQUIRE(seen[0].url.find("sesame") == std::string::npos);
  REQUIRE_FALSE(logs.contains("sesame"));
  REQUIRE_FALSE(logs.contains(auth.token));

  auto wrong = [](const HttpRequest&) -> json { return failed(40, "Wrong username or password"); };
  try {
    NavidromeClient::sign_in("nd.local", "brett", "nope", wrong);
    FAIL("expected an error");
  } catch (const NavidromeError& exc) {
    REQUIRE(exc.unauthorized());
    REQUIRE(std::string(exc.what()).find("username and password") != std::string::npos);
  }
  REQUIRE_THROWS_AS(NavidromeClient::sign_in("nd.local", "", "x", wrong), NavidromeError);
  REQUIRE_THROWS_AS(NavidromeClient::sign_in("nd.local", "b", "", wrong), NavidromeError);
  auto not_subsonic = [](const HttpRequest&) -> json { return json{{"hello", 1}}; };
  REQUIRE_THROWS_AS(NavidromeClient::sign_in("nd.local", "b", "x", not_subsonic), NavidromeError);
}

TEST_CASE("the auth file is owner-only and round-trips", "[navidrome]") {
  test::TempDir dir("tv-cpp-test-navidrome-auth");
  const auto path = dir.path() / "navidrome.json";
  tv::save_navidrome_auth(signed_in_auth(), path);
  struct stat st {};
  REQUIRE(::stat(path.c_str(), &st) == 0);
  REQUIRE((st.st_mode & 0777) == 0600);
  const auto loaded = tv::load_navidrome_auth(path);
  REQUIRE(loaded.signed_in());
  REQUIRE(loaded.token == "tok-SECRET");
  REQUIRE(loaded.salt == "s4lt");
  REQUIRE_FALSE(tv::load_navidrome_auth(dir.path() / "missing.json").signed_in());
}

TEST_CASE("browsing parses playlists, artists, albums, genres and songs", "[navidrome]") {
  std::vector<std::string> urls;
  NavidromeClient client(signed_in_auth(), [&](const HttpRequest& r) -> json {
    urls.push_back(r.url);
    const auto& u = r.url;
    auto reply = [](const char* body) { return ok(json::parse(body)); };
    if (u.find("/getPlaylists.view") != std::string::npos) {
      return reply(R"({"playlists": {"playlist": [
          {"id": "p2", "name": "Zed", "songCount": 3, "duration": 600},
          {"id": "p1", "name": "alpha", "songCount": 2}]}})");
    }
    if (u.find("/getArtists.view") != std::string::npos) {
      return reply(R"({"artists": {"index": [
          {"name": "A", "artist": [{"id": "ar1", "name": "ABBA", "albumCount": 2}]},
          {"name": "Q", "artist": {"id": "ar2", "name": "Queen", "albumCount": 1}}]}})");
    }
    if (u.find("/getAlbumList2.view") != std::string::npos) {
      return reply(R"({"albumList2": {"album": [
          {"id": "al1", "name": "Arrival", "artist": "ABBA", "year": 1976, "songCount": 2}]}})");
    }
    if (u.find("/getGenres.view") != std::string::npos) {
      return reply(R"({"genres": {"genre": [{"value": "Rock", "songCount": 5},
          {"value": "Empty", "songCount": 0}, {"value": "Disco", "songCount": 2}]}})");
    }
    if (u.find("/getArtist.view") != std::string::npos) {
      return reply(R"({"artist": {"album": [{"id": "al2", "name": "Later", "year": 1980},
          {"id": "al1", "name": "Arrival", "year": 1976}]}})");
    }
    if (u.find("/getAlbum.view") != std::string::npos) {
      if (u.find("id=al1") != std::string::npos) {
        return reply(R"({"album": {"song": [
            {"id": "s2", "title": "Two", "track": 2, "duration": 200},
            {"id": "s1", "title": "One", "track": 1, "duration": 180, "artist": "ABBA",
             "album": "Arrival", "albumId": "al1", "coverArt": "al-al1"},
            {"id": "nodur", "title": "Broken"}]}})");
      }
      return reply(R"({"album": {"song": [
          {"id": "s4", "title": "Four", "track": 2, "duration": 200},
          {"id": "s3", "title": "Three", "track": 1, "duration": 180}]}})");
    }
    if (u.find("/getSongsByGenre.view") != std::string::npos) {
      return reply(R"({"songsByGenre": {"song": [{"id": "g1", "title": "G", "duration": 100}]}})");
    }
    if (u.find("/getPlaylist.view") != std::string::npos) {
      return reply(R"({"playlist": {"entry": [{"id": "e1", "title": "E", "duration": 99}]}})");
    }
    if (u.find("/getSong.view") != std::string::npos) {
      if (u.find("id=gone") != std::string::npos) {
        return failed(70, "Song not found");
      }
      return reply(R"({"song": {"id": "s1", "title": "One", "duration": 180}})");
    }
    return ok();
  });

  const auto playlists = client.playlists();
  REQUIRE(playlists.size() == 2);
  REQUIRE(playlists[0].name == "alpha");  // sorted, case-insensitive
  REQUIRE(playlists[1].song_count == 3);
  const auto artists = client.artists();
  REQUIRE(artists.size() == 2);  // a single object where a list was expected still counts
  REQUIRE(artists[1].name == "Queen");
  REQUIRE(client.albums().at(0).year == 1976);
  const auto genres = client.genres();
  REQUIRE(genres.size() == 2);  // empty genres are left out
  REQUIRE(genres[0].id == "Disco");

  const auto album = client.album_songs("al1");
  REQUIRE(album.size() == 2);  // the song without a duration is dropped
  REQUIRE(album[0].id == "s1");  // track order
  REQUIRE(album[0].cover_art == "al-al1");
  const auto artist = client.artist_songs("ar1");
  REQUIRE(artist.size() == 4);
  REQUIRE(artist[0].id == "s1");  // the 1976 album first
  REQUIRE(artist[3].id == "s4");
  REQUIRE(client.genre_songs("Rock & Roll").at(0).id == "g1");
  REQUIRE(urls.back().find("genre=Rock%20%26%20Roll") != std::string::npos);
  REQUIRE(client.playlist_songs("p1").at(0).id == "e1");
  REQUIRE(client.song("s1").title == "One");
  try {
    client.song("gone");
    FAIL("expected an error");
  } catch (const NavidromeError& exc) {
    REQUIRE_FALSE(exc.unauthorized());
  }
}

TEST_CASE("stream and cover URLs carry the auth; an expired sign-in is reported", "[navidrome]") {
  test::LogCapture logs;
  NavidromeClient client(signed_in_auth(), [](const HttpRequest&) -> json {
    return failed(40, "Wrong username or password");
  });
  const auto stream = client.stream_url("s 1");
  REQUIRE(stream.rfind("http://nd.local:4533/rest/stream.view?", 0) == 0);
  REQUIRE(param(stream, "id") == "s%201");
  REQUIRE(param(stream, "format") == "raw");
  REQUIRE(param(stream, "t") == "tok-SECRET");
  REQUIRE(param(client.cover_url("al-1"), "size") == "600");
  REQUIRE(client.cover_url("").empty());
  try {
    client.playlists();
    FAIL("expected an error");
  } catch (const NavidromeError& exc) {
    REQUIRE(exc.unauthorized());
    REQUIRE(std::string(exc.what()).find("Sign in again") != std::string::npos);
  }
  REQUIRE_THROWS_AS(NavidromeClient(tv::NavidromeAuth{}).playlists(), NavidromeError);
  REQUIRE_FALSE(logs.contains("tok-SECRET"));
}

// ---- provider -----------------------------------------------------------------

#include "model/media_provider.hpp"

TEST_CASE("the music pool follows each source's order and drops repeats", "[navidrome][music]") {
  NavidromeClient client(signed_in_auth(), [](const HttpRequest& r) -> json {
    const auto& u = r.url;
    auto reply = [](const char* body) { return ok(json::parse(body)); };
    if (u.find("/getPlaylist.view") != std::string::npos) {
      return reply(R"({"playlist": {"entry": [
          {"id": "p2", "title": "Second", "duration": 100, "artist": "B", "album": "Y",
           "albumId": "alY", "coverArt": "al-alY"},
          {"id": "p1", "title": "First", "duration": 90, "artist": "A", "albumId": "alX"}]}})");
    }
    if (u.find("/getAlbum.view") != std::string::npos) {
      return reply(R"({"album": {"song": [
          {"id": "p1", "title": "First", "track": 2, "duration": 90},
          {"id": "a1", "title": "Opener", "track": 1, "discNumber": 1, "duration": 120,
           "artist": "A", "album": "X", "albumId": "alX"}]}})");
    }
    return ok();
  });
  tv::VirtualChannelDef def = tv::default_def(tv::Provider::Navidrome);
  def.name = "Mix";
  def.sources = {{tv::SourceKind::Playlist, "pl", "Faves"},
                 {tv::SourceKind::Album, "alX", "X"},
                 {tv::SourceKind::Series, "nope", "A TV show"}};  // ignored
  const auto pool = tv::build_music_pool(def, client);
  REQUIRE(pool.size() == 3);
  REQUIRE(pool[0].id == "p2");  // playlist order
  REQUIRE(pool[1].id == "p1");
  REQUIRE(pool[2].id == "a1");  // then the album, minus the song already added
  REQUIRE(pool[0].title == "Second");
  REQUIRE(pool[0].episode_title == "B \xc2\xb7 Y");
  REQUIRE(pool[0].art_id == "al-alY");
  REQUIRE(pool[1].art_id == "alX");  // no cover id: the album's
  REQUIRE(pool[1].episode_title == "A");
  REQUIRE(pool[2].episode == 1);
  REQUIRE(pool[2].runtime == 120);
}

TEST_CASE("the Navidrome provider plays songs with their cover and lists the library",
          "[navidrome][music]") {
  test::LogCapture logs;
  tv::NavidromeProvider provider(signed_in_auth(), [](const HttpRequest& r) -> json {
    if (r.url.find("/getArtists.view") != std::string::npos) {
      return ok(json::parse(R"({"artists": {"index": [{"artist":
          [{"id": "ar1", "name": "ABBA", "albumCount": 1}]}]}})"));
    }
    if (r.url.find("/getSong.view") != std::string::npos) {
      return r.url.find("id=gone") != std::string::npos ? failed(70, "not found")
                                                        : failed(40, "Wrong username or password");
    }
    return ok();
  });
  REQUIRE(provider.signed_in());
  REQUIRE(provider.source_kinds().front() == tv::SourceKind::Playlist);
  tv::PoolItem item;
  item.id = "s1";
  item.art_id = "al-1";
  const auto media = provider.media(item);
  REQUIRE(media.url.find("/rest/stream.view?") != std::string::npos);
  REQUIRE(media.cover_url.find("/rest/getCoverArt.view?") != std::string::npos);
  REQUIRE(param(media.cover_url, "id") == "al-1");
  REQUIRE(media.headers.empty());

  const auto artists = provider.browse(tv::SourceKind::Artist);
  REQUIRE(artists.size() == 1);
  REQUIRE(artists[0].label == "ABBA");
  REQUIRE(artists[0].detail == "1 album");

  REQUIRE(provider.check_item("gone") == tv::ItemStatus::Missing);
  REQUIRE(provider.check_item("s1") == tv::ItemStatus::Unauthorized);
  REQUIRE_FALSE(tv::NavidromeProvider(tv::NavidromeAuth{}).signed_in());
  REQUIRE_FALSE(logs.contains("tok-SECRET"));
}

// ---- discovery ----------------------------------------------------------------

#include "model/lan_scan.hpp"

TEST_CASE("subnet_hosts lists a /24 at most, without network and broadcast", "[navidrome][lan]") {
  const auto hosts = tv::subnet_hosts("192.168.1.40", 24);
  REQUIRE(hosts.size() == 254);
  REQUIRE(hosts.front() == "192.168.1.1");
  REQUIRE(hosts.back() == "192.168.1.254");
  REQUIRE(tv::subnet_hosts("10.0.7.9", 16).size() == 254);  // capped to our /24
  REQUIRE(tv::subnet_hosts("10.0.7.9", 16).front() == "10.0.7.1");
  REQUIRE(tv::subnet_hosts("192.168.1.40", 30) ==
          std::vector<std::string>{"192.168.1.41", "192.168.1.42"});
  REQUIRE(tv::subnet_hosts("192.168.1.40", 32) == std::vector<std::string>{"192.168.1.40"});
  REQUIRE(tv::subnet_hosts("not an ip", 24).empty());
  const auto lan = tv::lan_hosts();
  REQUIRE(std::find(lan.begin(), lan.end(), "127.0.0.1") != lan.end());
}

TEST_CASE("probing identifies Subsonic servers without credentials", "[navidrome][lan]") {
  std::string seen;
  auto navidrome = [&](const HttpRequest& r) -> json {
    seen = r.url;
    return failed(10, "Required parameter is missing");  // no credentials sent
  };
  auto reply = navidrome(HttpRequest{});
  reply["subsonic-response"]["type"] = "navidrome";
  reply["subsonic-response"]["serverVersion"] = "0.55.2";
  const auto server =
      tv::probe_navidrome("http://h:4533", [&](const HttpRequest& r) -> json {
        seen = r.url;
        return reply;
      });
  REQUIRE(server);
  REQUIRE(server->name == "Navidrome 0.55.2");
  REQUIRE(server->label() == "Navidrome 0.55.2 \xc2\xb7 http://h:4533");
  REQUIRE(seen.rfind("http://h:4533/rest/ping.view?", 0) == 0);
  REQUIRE(seen.find("u=") == std::string::npos);  // no user, token or salt
  REQUIRE(seen.find("t=") == std::string::npos);

  REQUIRE_FALSE(tv::probe_navidrome("http://h:4533", [](const HttpRequest&) -> json {
    return json{{"Items", json::array()}};  // something else on the port
  }));
  REQUIRE_FALSE(tv::probe_navidrome("http://h:4533", [](const HttpRequest&) -> json {
    throw tv::HdhrError("refused", true);
  }));
}

TEST_CASE("discovery pings only hosts with the port open", "[navidrome][lan]") {
  // A real listening socket on 127.0.0.1 stands in for a server.
  test::LocalHttpServer server([](const std::string&) {
    return test::LocalHttpServer::json(
        R"({"subsonic-response": {"status": "failed", "type": "navidrome",
            "serverVersion": "0.55.2", "error": {"code": 10}}})");
  });
  const auto port = static_cast<std::uint16_t>(std::stoi(server.base().substr(17)));
  // 127.0.0.2 also routes to loopback but nothing listens there for this port.
  const auto found = tv::discover_navidrome_servers({"127.0.0.1", "127.0.0.2", "bad"}, port, 1.0);
  REQUIRE(found.size() == 1);
  REQUIRE(found[0].address == server.base());
  REQUIRE(found[0].name == "Navidrome 0.55.2");
  // The port check connects without sending anything; one ping follows.
  std::size_t pings = 0;
  for (const auto& path : server.paths()) {
    pings += path.rfind("/rest/ping.view?", 0) == 0 ? 1 : 0;
  }
  REQUIRE(pings == 1);
}
