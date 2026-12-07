#include "model/navidrome.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"
#include "model/jellyfin.hpp"  // url_encode
#include "model/lan_scan.hpp"
#include "model/md5.hpp"
#include "model/persist.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <future>
#include <random>
#include <set>
#include <tuple>

namespace tv {
namespace {

using json = nlohmann::json;

constexpr int kPageSize = 500;
constexpr int kMaxPages = 200;  // 100k albums or songs per listing at most

const HttpService& navidrome_http_service() {
  static const HttpService service{
      "Navidrome",
      "the Navidrome server",
      "the Navidrome server",
      "Is the server running?",
      "Check the server address.",
      "Check the Navidrome server's logs.",
  };
  return service;
}

std::string trim(std::string s) {
  auto not_space = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
  return s;
}

std::string lower(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

std::string str(const json& obj, const char* key) {
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return {};
  }
  if (it->is_string()) {
    return it->get<std::string>();
  }
  if (it->is_number_integer()) {
    return std::to_string(it->get<long long>());
  }
  return {};
}

long long number(const json& obj, const char* key, long long fallback) {
  const auto it = obj.find(key);
  if (it == obj.end()) {
    return fallback;
  }
  if (it->is_number()) {
    return it->get<long long>();
  }
  return fallback;
}

/** Subsonic JSON may give a single object where a list is expected. */
std::vector<json> as_list(const json& parent, const char* key) {
  std::vector<json> out;
  if (!parent.is_object()) {
    return out;
  }
  const auto it = parent.find(key);
  if (it == parent.end()) {
    return out;
  }
  if (it->is_array()) {
    for (const auto& v : *it) {
      if (v.is_object()) {
        out.push_back(v);
      }
    }
  } else if (it->is_object()) {
    out.push_back(*it);
  }
  return out;
}

const json& child(const json& parent, const char* key) {
  static const json kEmpty = json::object();
  if (!parent.is_object()) {
    return kEmpty;
  }
  const auto it = parent.find(key);
  return it != parent.end() && it->is_object() ? *it : kEmpty;
}

std::string new_salt() {
  static const char* hex = "0123456789abcdef";
  std::mt19937_64 rng{std::random_device{}()};
  std::string salt;
  for (int i = 0; i < 16; ++i) {
    salt.push_back(hex[rng() & 0xF]);
  }
  return salt;
}

NavidromeTransport default_transport() {
  return [](const HttpRequest& request) { return http_request_json(request); };
}

constexpr const char* kSessionRejected =
    "Navidrome no longer accepts this sign-in. Sign in again under Settings → Manage Connections… (Navidrome)";

/** Throws NavidromeError for a failed Subsonic reply; returns the response object. */
json check_reply(const json& reply, const char* unauthorized_message) {
  if (!reply.is_object() || !reply.contains("subsonic-response") ||
      !reply["subsonic-response"].is_object()) {
    throw NavidromeError("The server did not answer like a Navidrome (Subsonic) server.");
  }
  const json& body = reply["subsonic-response"];
  if (str(body, "status") == "ok") {
    return body;
  }
  const json& error = child(body, "error");
  const auto code = number(error, "code", 0);
  const std::string message = str(error, "message");
  // 40 wrong credentials, 41 token sign-in not supported (LDAP users),
  // 44 invalid API key, 50 not authorized.
  if (code == 40 || code == 41 || code == 44 || code == 50) {
    throw NavidromeError(code == 41 ? "This Navidrome account cannot use token sign-in."
                                    : unauthorized_message,
                         false, true);
  }
  throw NavidromeError("Navidrome: " + (message.empty() ? "request failed" : message) +
                       " (error " + std::to_string(code) + ")");
}

/** Runs `fn`, turning transport errors into NavidromeError. */
template <typename Fn>
json translate(Fn fn, const char* unauthorized_message) {
  try {
    return fn();
  } catch (const HdhrError& exc) {
    if (exc.http_status() == 401 || exc.http_status() == 403) {
      throw NavidromeError(unauthorized_message, false, true);
    }
    throw NavidromeError(exc.what(), exc.connectivity(), false);
  }
}

NavidromeEntry entry_from(const json& v, const char* name_key = "name") {
  NavidromeEntry e;
  e.id = str(v, "id");
  e.name = str(v, name_key);
  e.artist = str(v, "artist");
  e.year = static_cast<int>(number(v, "year", 0));
  e.song_count = static_cast<int>(number(v, "songCount", -1));
  e.album_count = static_cast<int>(number(v, "albumCount", -1));
  e.duration = number(v, "duration", 0);
  return e;
}

}  // namespace

NavidromeError::NavidromeError(std::string message, bool connectivity, bool unauthorized)
    : std::runtime_error(std::move(message)),
      connectivity_(connectivity),
      unauthorized_(unauthorized) {}

// ---- auth file ------------------------------------------------------------

NavidromeAuth load_navidrome_auth(const std::filesystem::path& path_arg) {
  const auto path = path_arg.empty() ? Paths::navidrome_file() : path_arg;
  NavidromeAuth auth;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return auth;
  }
  try {
    std::ifstream in(path);
    json data;
    in >> data;
    if (!data.is_object()) {
      TV_LOG_WARN(log::kNavidrome, "{} is not a JSON object; ignoring it", path.string());
      return auth;
    }
    auth.server_url = str(data, "server_url");
    auth.server_name = str(data, "server_name");
    auth.user = str(data, "user");
    auth.salt = str(data, "salt");
    auth.token = str(data, "token");
  } catch (const std::exception& exc) {
    TV_LOG_WARN(log::kNavidrome, "Could not read {}: {}", path.string(), log::describe(exc));
  }
  return auth;
}

void save_navidrome_auth(const NavidromeAuth& auth, const std::filesystem::path& path_arg) {
  const auto path = path_arg.empty() ? Paths::navidrome_file() : path_arg;
  const json data{{"server_url", auth.server_url}, {"server_name", auth.server_name},
                  {"user", auth.user},             {"salt", auth.salt},
                  {"token", auth.token}};
  write_file_atomic(path, data.dump(2) + "\n", true);
}

// ---- addresses --------------------------------------------------------------

std::string normalize_navidrome_url(const std::string& input) {
  std::string text = trim(input);
  if (text.empty()) {
    throw NavidromeError("Enter the Navidrome server address.");
  }
  const bool had_scheme = text.find("://") != std::string::npos;
  if (!had_scheme) {
    text = "http://" + text;
  }
  const auto scheme_end = text.find("://");
  const std::string scheme = lower(text.substr(0, scheme_end));
  if (scheme != "http" && scheme != "https") {
    throw NavidromeError("Enter an http:// or https:// address.");
  }
  std::string rest = text.substr(scheme_end + 3);
  const auto slash = rest.find('/');
  std::string host = rest.substr(0, slash);
  std::string path = slash == std::string::npos ? std::string() : rest.substr(slash);
  if (host.empty() || host.find('@') != std::string::npos) {
    throw NavidromeError("Enter a valid server address, e.g. 192.168.1.40:4533.");
  }
  const auto bracket = host.rfind(']');
  const auto colon = host.rfind(':');
  const bool has_port =
      colon != std::string::npos && (bracket == std::string::npos || colon > bracket);
  if (!has_port && !had_scheme) {
    host += ":" + std::to_string(kNavidromeDefaultPort);
  }
  const auto cut = path.find_first_of("?#");
  if (cut != std::string::npos) {
    path.erase(cut);
  }
  // A pasted web-app address ("…/app/", "…/app/#/album/…") or API path.
  for (const char* marker : {"/app", "/rest"}) {
    const auto at = path.find(marker);
    if (at != std::string::npos &&
        (at + std::string(marker).size() == path.size() ||
         path[at + std::string(marker).size()] == '/')) {
      path.erase(at);
    }
  }
  while (!path.empty() && path.back() == '/') {
    path.pop_back();
  }
  return scheme + "://" + host + path;
}

// ---- discovery --------------------------------------------------------------

std::string NavidromeServer::label() const { return name + " \xc2\xb7 " + address; }

std::optional<NavidromeServer> probe_navidrome(const std::string& base_url,
                                               NavidromeTransport transport, double timeout) {
  if (!transport) {
    transport = default_transport();
  }
  try {
    HttpRequest request;
    request.url = base_url + "/rest/ping.view?v=" + std::string(kSubsonicApiVersion) +
                  "&c=tv-cpp&f=json";
    request.timeout = timeout;
    request.service = &navidrome_http_service();
    const json reply = transport(request);
    if (!reply.is_object() || !reply.contains("subsonic-response") ||
        !reply["subsonic-response"].is_object()) {
      return std::nullopt;
    }
    const json& body = reply["subsonic-response"];
    std::string name = str(body, "type");
    if (name.empty()) {
      name = "Subsonic server";
    } else {
      name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    }
    const std::string version = str(body, "serverVersion");
    if (!version.empty()) {
      name += " " + version;
    }
    return NavidromeServer{name, base_url};
  } catch (const std::exception& exc) {
    TV_LOG_TRACE(log::kNavidrome, "{} is not a Navidrome server: {}", base_url,
                 log::describe(exc));
    return std::nullopt;
  }
}

std::vector<NavidromeServer> discover_navidrome_servers(double timeout) {
  return discover_navidrome_servers(lan_hosts(), kNavidromeDefaultPort, timeout);
}

std::vector<NavidromeServer> discover_navidrome_servers(const std::vector<std::string>& hosts,
                                                        std::uint16_t port, double timeout,
                                                        const NavidromeProbe& probe_arg) {
  const auto started = std::chrono::steady_clock::now();
  const NavidromeProbe probe =
      probe_arg ? probe_arg : [](const std::string& url) { return probe_navidrome(url); };
  const auto open = tcp_scan(hosts, port, timeout);
  std::vector<std::future<std::optional<NavidromeServer>>> pings;
  for (const auto& host : open) {
    pings.push_back(std::async(std::launch::async, probe,
                               "http://" + host + ":" + std::to_string(port)));
  }
  std::vector<NavidromeServer> found;
  for (auto& ping : pings) {
    if (auto server = ping.get()) {
      found.push_back(std::move(*server));
    }
  }
  // A server on this machine answers on 127.0.0.1 and on our LAN address:
  // keep the LAN address, which also works from elsewhere.
  const std::string loopback = "http://127.0.0.1:" + std::to_string(port);
  const auto local = std::find_if(found.begin(), found.end(),
                                  [&](const NavidromeServer& s) { return s.address == loopback; });
  if (local != found.end() &&
      std::any_of(found.begin(), found.end(), [&](const NavidromeServer& s) {
        return s.address != loopback && s.name == local->name;
      })) {
    found.erase(local);
  }
  // LAN addresses first (they work from other machines too), then by address.
  std::sort(found.begin(), found.end(), [&](const NavidromeServer& a, const NavidromeServer& b) {
    return std::make_tuple(a.address == loopback, a.address) <
           std::make_tuple(b.address == loopback, b.address);
  });
  for (const auto& server : found) {
    TV_LOG_DEBUG(log::kNavidrome, "Discovered {} at {}", server.name, server.address);
  }
  TV_LOG_INFO(log::kNavidrome,
              "Found {} Navidrome server(s) on the local network ({} address(es), {} open, {} ms)",
              found.size(), hosts.size(), open.size(),
              static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - started)
                                         .count()));
  return found;
}

// ---- songs ------------------------------------------------------------------

std::vector<NavidromeSong> parse_navidrome_songs(const json& songs) {
  std::vector<NavidromeSong> out;
  if (!songs.is_array()) {
    return out;
  }
  for (const auto& v : songs) {
    if (!v.is_object() || (v.contains("isDir") && v["isDir"].is_boolean() && v["isDir"])) {
      continue;
    }
    NavidromeSong s;
    s.id = str(v, "id");
    s.duration = number(v, "duration", 0);
    if (s.id.empty() || s.duration <= 0) {
      continue;
    }
    s.title = str(v, "title");
    s.artist = str(v, "artist");
    s.album = str(v, "album");
    s.album_id = str(v, "albumId");
    s.cover_art = str(v, "coverArt");
    s.track = static_cast<int>(number(v, "track", 0));
    s.disc = static_cast<int>(number(v, "discNumber", 0));
    s.year = static_cast<int>(number(v, "year", 0));
    if (s.title.empty()) {
      s.title = "Untitled";
    }
    out.push_back(std::move(s));
  }
  return out;
}

namespace {

std::vector<NavidromeSong> songs_of(const json& parent, const char* key) {
  json list = json::array();
  for (auto& v : as_list(parent, key)) {
    list.push_back(std::move(v));
  }
  return parse_navidrome_songs(list);
}

}  // namespace

// ---- client -----------------------------------------------------------------

NavidromeClient::NavidromeClient(NavidromeAuth auth, NavidromeTransport transport,
                                 double timeout)
    : auth_(std::move(auth)),
      transport_(transport ? std::move(transport) : default_transport()),
      timeout_(timeout) {}

NavidromeAuth NavidromeClient::sign_in(const std::string& server_url, const std::string& user,
                                       const std::string& password,
                                       NavidromeTransport transport, double timeout) {
  NavidromeAuth auth;
  auth.server_url = normalize_navidrome_url(server_url);
  auth.user = trim(user);
  if (auth.user.empty()) {
    throw NavidromeError("Enter your Navidrome username.");
  }
  if (password.empty()) {
    throw NavidromeError("Enter your Navidrome password.");
  }
  auth.salt = new_salt();
  auth.token = md5_hex(password + auth.salt);
  TV_LOG_INFO(log::kNavidrome, "Signing in to {} as '{}'", auth.server_url, auth.user);
  const NavidromeClient client(auth, std::move(transport), timeout);
  const json body =
      client.call("ping", {}, "Navidrome rejected the sign-in. Check the username and password.");
  const std::string type = str(body, "type");
  const std::string version = str(body, "serverVersion");
  auth.server_name = type.empty() ? "Subsonic server" : type;
  if (!auth.server_name.empty()) {
    auth.server_name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(auth.server_name[0])));
  }
  if (!version.empty()) {
    auth.server_name += " " + version;
  }
  TV_LOG_INFO(log::kNavidrome, "Signed in to {} as '{}'", auth.server_name, auth.user);
  return auth;
}

std::string NavidromeClient::rest_url(const std::string& method,
                                      const std::string& params) const {
  std::string url = auth_.server_url + "/rest/" + method + ".view?u=" + url_encode(auth_.user) +
                    "&t=" + url_encode(auth_.token) + "&s=" + url_encode(auth_.salt) +
                    "&v=" + kSubsonicApiVersion + "&c=tv-cpp&f=json";
  if (!params.empty()) {
    url += "&" + params;
  }
  return url;
}

json NavidromeClient::call(const std::string& method, const std::string& params,
                           const char* rejected) const {
  if (!auth_.signed_in()) {
    throw NavidromeError("Not signed in to Navidrome. Use Settings → Manage Connections… (Navidrome)", false,
                         true);
  }
  HttpRequest request;
  request.url = rest_url(method, params);
  request.timeout = timeout_;
  request.max_bytes = kNavidromeMaxResponseBytes;
  request.service = &navidrome_http_service();
  const char* message = rejected ? rejected : kSessionRejected;
  return check_reply(translate([&] { return transport_(request); }, message), message);
}

std::vector<NavidromeEntry> NavidromeClient::playlists() const {
  std::vector<NavidromeEntry> out;
  for (const auto& v : as_list(child(call("getPlaylists"), "playlists"), "playlist")) {
    out.push_back(entry_from(v));
  }
  std::sort(out.begin(), out.end(),
            [](const NavidromeEntry& a, const NavidromeEntry& b) { return lower(a.name) < lower(b.name); });
  return out;
}

std::vector<NavidromeEntry> NavidromeClient::artists() const {
  std::vector<NavidromeEntry> out;
  for (const auto& index : as_list(child(call("getArtists"), "artists"), "index")) {
    for (const auto& v : as_list(index, "artist")) {
      out.push_back(entry_from(v));
    }
  }
  return out;
}

std::vector<NavidromeEntry> NavidromeClient::albums() const {
  std::vector<NavidromeEntry> out;
  for (int page = 0; page < kMaxPages; ++page) {
    const auto list =
        as_list(child(call("getAlbumList2", "type=alphabeticalByName&size=" +
                                                std::to_string(kPageSize) + "&offset=" +
                                                std::to_string(page * kPageSize)),
                      "albumList2"),
                "album");
    for (const auto& v : list) {
      out.push_back(entry_from(v));
    }
    if (static_cast<int>(list.size()) < kPageSize) {
      break;
    }
  }
  return out;
}

std::vector<NavidromeEntry> NavidromeClient::genres() const {
  std::vector<NavidromeEntry> out;
  for (const auto& v : as_list(child(call("getGenres"), "genres"), "genre")) {
    auto e = entry_from(v, "value");
    e.id = e.name;
    if (!e.name.empty() && e.song_count != 0) {
      out.push_back(std::move(e));
    }
  }
  std::sort(out.begin(), out.end(),
            [](const NavidromeEntry& a, const NavidromeEntry& b) { return lower(a.name) < lower(b.name); });
  return out;
}

std::vector<NavidromeSong> NavidromeClient::playlist_songs(const std::string& playlist_id) const {
  return songs_of(child(call("getPlaylist", "id=" + url_encode(playlist_id)), "playlist"),
                  "entry");
}

std::vector<NavidromeSong> NavidromeClient::album_songs(const std::string& album_id) const {
  auto songs = songs_of(child(call("getAlbum", "id=" + url_encode(album_id)), "album"), "song");
  std::stable_sort(songs.begin(), songs.end(), [](const NavidromeSong& a, const NavidromeSong& b) {
    return std::tie(a.disc, a.track) < std::tie(b.disc, b.track);
  });
  return songs;
}

std::vector<NavidromeSong> NavidromeClient::artist_songs(const std::string& artist_id) const {
  auto albums = as_list(child(call("getArtist", "id=" + url_encode(artist_id)), "artist"), "album");
  std::stable_sort(albums.begin(), albums.end(), [](const json& a, const json& b) {
    return std::make_tuple(number(a, "year", 0), lower(str(a, "name"))) <
           std::make_tuple(number(b, "year", 0), lower(str(b, "name")));
  });
  std::vector<NavidromeSong> out;
  for (const auto& album : albums) {
    const auto id = str(album, "id");
    if (id.empty()) {
      continue;
    }
    auto songs = album_songs(id);
    out.insert(out.end(), std::make_move_iterator(songs.begin()),
               std::make_move_iterator(songs.end()));
  }
  return out;
}

std::vector<NavidromeSong> NavidromeClient::genre_songs(const std::string& genre) const {
  std::vector<NavidromeSong> out;
  for (int page = 0; page < kMaxPages; ++page) {
    const auto body = call("getSongsByGenre", "genre=" + url_encode(genre) + "&count=" +
                                                  std::to_string(kPageSize) + "&offset=" +
                                                  std::to_string(page * kPageSize));
    const auto& holder = child(body, "songsByGenre");
    const auto raw = as_list(holder, "song").size();
    auto songs = songs_of(holder, "song");
    out.insert(out.end(), std::make_move_iterator(songs.begin()),
               std::make_move_iterator(songs.end()));
    if (static_cast<int>(raw) < kPageSize) {
      break;
    }
  }
  return out;
}

NavidromeSong NavidromeClient::song(const std::string& song_id) const {
  const auto songs = songs_of(call("getSong", "id=" + url_encode(song_id)), "song");
  if (songs.empty()) {
    throw NavidromeError("This song is no longer in the Navidrome library.");
  }
  return songs.front();
}

std::string NavidromeClient::stream_url(const std::string& song_id) const {
  return rest_url("stream", "id=" + url_encode(song_id) + "&format=raw");
}

std::string NavidromeClient::cover_url(const std::string& cover_art_id) const {
  if (cover_art_id.empty()) {
    return {};
  }
  return rest_url("getCoverArt", "id=" + url_encode(cover_art_id) + "&size=600");
}

}  // namespace tv
