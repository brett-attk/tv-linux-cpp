#include "model/jellyfin.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"
#include "model/hdhr_discover.hpp"
#include "model/persist.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <tuple>

#include <unistd.h>

#ifndef TV_CPP_VERSION
#define TV_CPP_VERSION "0.0.0"
#endif

namespace tv {
namespace {

using json = nlohmann::json;

const HttpService& jellyfin_http_service() {
  static const HttpService service{
      "Jellyfin",
      "the Jellyfin server",
      "the Jellyfin server",
      "Is the server running?",
      "Check the server address.",
      "Check the Jellyfin server's logs.",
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

/** Strips characters that would break the quoted header syntax. */
std::string header_safe(std::string s) {
  s.erase(std::remove_if(s.begin(), s.end(),
                         [](char c) { return c == '"' || c == '\r' || c == '\n' || c == ','; }),
          s.end());
  return s;
}

std::string host_name() {
  char buf[256] = {};
  if (::gethostname(buf, sizeof(buf) - 1) != 0 || buf[0] == '\0') {
    return "Linux";
  }
  return buf;
}

std::string str(const json& obj, const char* key) {
  const auto it = obj.find(key);
  return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int integer(const json& obj, const char* key, int fallback) {
  const auto it = obj.find(key);
  return it != obj.end() && it->is_number_integer() ? it->get<int>() : fallback;
}

JellyfinTransport default_transport() {
  return [](const HttpRequest& request) { return http_request_json(request); };
}

/** Runs `fn`, turning transport errors into JellyfinError. */
template <typename Fn>
auto translate(Fn fn, const char* unauthorized_message) -> decltype(fn()) {
  try {
    return fn();
  } catch (const HdhrError& exc) {
    if (exc.http_status() == 401) {
      throw JellyfinError(unauthorized_message, false, true);
    }
    throw JellyfinError(exc.what(), exc.connectivity(), false);
  }
}

constexpr const char* kSessionExpired =
    "Jellyfin no longer accepts this sign-in. Sign in again under Settings → Manage Connections… (Jellyfin)";

// User data stays on: Jellyfin (10.11) only fills in RecursiveItemCount (a
// series' episode count) when it is. Nothing is written; it is only read.
constexpr const char* kItemQuery =
    "Recursive=true&SortBy=SortName&SortOrder=Ascending&EnableImages=false"
    "&Fields=Overview,RecursiveItemCount,ChildCount";

}  // namespace

JellyfinError::JellyfinError(std::string message, bool connectivity, bool unauthorized)
    : std::runtime_error(std::move(message)),
      connectivity_(connectivity),
      unauthorized_(unauthorized) {}

std::string url_encode(const std::string& text) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : text) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0xF]);
    }
  }
  return out;
}

// ---- auth file ------------------------------------------------------------

JellyfinAuth load_jellyfin_auth(const std::filesystem::path& path_arg) {
  const auto path = path_arg.empty() ? Paths::jellyfin_file() : path_arg;
  JellyfinAuth auth;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return auth;
  }
  try {
    std::ifstream in(path);
    json data;
    in >> data;
    if (!data.is_object()) {
      TV_LOG_WARN(log::kJellyfin, "{} is not a JSON object; ignoring it", path.string());
      return auth;
    }
    auth.server_url = str(data, "server_url");
    auth.server_name = str(data, "server_name");
    auth.user_id = str(data, "user_id");
    auth.user_name = str(data, "user_name");
    auth.device_id = str(data, "device_id");
    auth.access_token = str(data, "access_token");
  } catch (const std::exception& exc) {
    TV_LOG_WARN(log::kJellyfin, "Could not read {}: {}", path.string(), log::describe(exc));
  }
  return auth;
}

void save_jellyfin_auth(const JellyfinAuth& auth, const std::filesystem::path& path_arg) {
  const auto path = path_arg.empty() ? Paths::jellyfin_file() : path_arg;
  const json data{{"server_url", auth.server_url},   {"server_name", auth.server_name},
                  {"user_id", auth.user_id},         {"user_name", auth.user_name},
                  {"device_id", auth.device_id},     {"access_token", auth.access_token}};
  write_file_atomic(path, data.dump(2) + "\n", true);
}

// ---- addresses and headers ---------------------------------------------------

std::string normalize_jellyfin_url(const std::string& input) {
  std::string text = trim(input);
  if (text.empty()) {
    throw JellyfinError("Enter the Jellyfin server address.");
  }
  bool had_scheme = text.find("://") != std::string::npos;
  if (!had_scheme) {
    text = "http://" + text;
  }
  const auto scheme_end = text.find("://");
  const std::string scheme = lower(text.substr(0, scheme_end));
  if (scheme != "http" && scheme != "https") {
    throw JellyfinError("Enter an http:// or https:// address.");
  }
  std::string rest = text.substr(scheme_end + 3);
  const auto slash = rest.find('/');
  std::string host = rest.substr(0, slash);
  std::string path = slash == std::string::npos ? std::string() : rest.substr(slash);
  if (host.empty() || host.find('@') != std::string::npos) {
    throw JellyfinError("Enter a valid server address, e.g. 192.168.1.40:8096.");
  }
  // Port present? (IPv6 literals are bracketed.)
  const auto bracket = host.rfind(']');
  const auto colon = host.rfind(':');
  const bool has_port =
      colon != std::string::npos && (bracket == std::string::npos || colon > bracket);
  if (!has_port && !had_scheme) {
    host += ":" + std::to_string(kJellyfinDefaultPort);
  }
  // Drop any query or fragment, a trailing slash and the web client's path
  // if the address was pasted from a browser.
  const auto hash = path.find_first_of("?#");
  if (hash != std::string::npos) {
    path.erase(hash);
  }
  for (const char* suffix : {"/web/index.html", "/web/", "/web"}) {
    const std::string s(suffix);
    if (path.size() >= s.size() && path.compare(path.size() - s.size(), s.size(), s) == 0) {
      path.erase(path.size() - s.size());
    }
  }
  while (!path.empty() && path.back() == '/') {
    path.pop_back();
  }
  return scheme + "://" + host + path;
}

std::string new_jellyfin_device_id() {
  std::mt19937_64 rng{std::random_device{}()};
  std::ostringstream oss;
  oss << std::hex;
  for (int i = 0; i < 2; ++i) {
    const auto v = rng();
    for (int b = 60; b >= 0; b -= 4) {
      oss << ((v >> b) & 0xF);
    }
  }
  return oss.str();
}

std::string jellyfin_auth_value(const std::string& device_id, const std::string& token) {
  std::string value = "MediaBrowser Client=\"Bun-Bun TV\", Device=\"" +
                      header_safe(host_name()) + "\", DeviceId=\"" +
                      header_safe(device_id) + "\", Version=\"" TV_CPP_VERSION "\"";
  if (!token.empty()) {
    value += ", Token=\"" + header_safe(token) + "\"";
  }
  return value;
}

// ---- discovery --------------------------------------------------------------

std::string JellyfinServer::label() const {
  return name.empty() ? address : name + " · " + address;
}

std::optional<JellyfinServer> parse_jellyfin_discover_reply(const std::string& payload) {
  try {
    const auto data = json::parse(payload);
    if (!data.is_object()) {
      return std::nullopt;
    }
    JellyfinServer server;
    server.id = str(data, "Id");
    server.name = str(data, "Name");
    server.address = str(data, "Address");
    if (server.address.empty()) {
      return std::nullopt;
    }
    server.address = normalize_jellyfin_url(server.address);
    return server;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

std::vector<JellyfinServer> discover_jellyfin_servers(double timeout) {
  return discover_jellyfin_servers(detail::broadcast_targets(), kJellyfinDiscoverPort,
                                   timeout);
}

std::vector<JellyfinServer> discover_jellyfin_servers(const std::vector<std::string>& targets,
                                                      std::uint16_t port, double timeout) {
  static const std::string kRequest = "who is JellyfinServer?";
  std::vector<JellyfinServer> found;
  std::set<std::string> seen;
  try {
    detail::udp_broadcast(
        targets, port, std::vector<std::uint8_t>(kRequest.begin(), kRequest.end()), timeout,
        "Jellyfin",
        [&](const std::vector<std::uint8_t>& packet, const std::string& ip) {
          auto server = parse_jellyfin_discover_reply(std::string(packet.begin(), packet.end()));
          if (!server) {
            TV_LOG_TRACE(log::kNet, "ignored {}-byte datagram from {}", packet.size(), ip);
            return;
          }
          const std::string key = server->id.empty() ? server->address : server->id;
          if (seen.insert(key).second) {
            TV_LOG_DEBUG(log::kJellyfin, "Discovered Jellyfin '{}' at {}", server->name,
                         server->address);
            found.push_back(std::move(*server));
          }
        });
  } catch (const HdhrError& exc) {
    throw JellyfinError(exc.what(), true);
  }
  std::sort(found.begin(), found.end(), [](const JellyfinServer& a, const JellyfinServer& b) {
    return std::tie(a.name, a.address) < std::tie(b.name, b.address);
  });
  TV_LOG_INFO(log::kJellyfin, "Found {} Jellyfin server(s) on the local network",
              found.size());
  return found;
}

// ---- items ------------------------------------------------------------------

std::string JellyfinItem::display_title() const {
  if (type == "Episode") {
    std::string out = series_name.empty() ? std::string() : series_name;
    if (season >= 0 && episode >= 0) {
      out += (out.empty() ? "" : " ") + std::string("S") + std::to_string(season) + "E" +
             std::to_string(episode);
    }
    if (!name.empty()) {
      out += (out.empty() ? "" : " · ") + name;
    }
    return out.empty() ? id : out;
  }
  if (type == "Movie" && year > 0) {
    return name + " (" + std::to_string(year) + ")";
  }
  return name.empty() ? id : name;
}

std::vector<JellyfinItem> parse_jellyfin_items(const json& payload) {
  const json* list = &payload;
  if (payload.is_object()) {
    const auto it = payload.find("Items");
    if (it == payload.end()) {
      return {};
    }
    list = &*it;
  }
  std::vector<JellyfinItem> items;
  if (!list->is_array()) {
    return items;
  }
  for (const auto& raw : *list) {
    if (!raw.is_object()) {
      continue;
    }
    JellyfinItem item;
    item.id = str(raw, "Id");
    if (item.id.empty()) {
      continue;
    }
    if (str(raw, "LocationType") == "Virtual") {
      continue;  // known to the server but no file (missing episode)
    }
    item.name = str(raw, "Name");
    item.type = str(raw, "Type");
    item.series_id = str(raw, "SeriesId");
    item.series_name = str(raw, "SeriesName");
    item.season = integer(raw, "ParentIndexNumber", -1);
    item.episode = integer(raw, "IndexNumber", -1);
    item.year = integer(raw, "ProductionYear", 0);
    item.overview = str(raw, "Overview");
    item.child_count = integer(raw, "ChildCount", 0);
    item.recursive_count = integer(raw, "RecursiveItemCount", -1);
    const auto ticks = raw.find("RunTimeTicks");
    if (ticks != raw.end() && ticks->is_number()) {
      item.runtime = static_cast<std::int64_t>(ticks->get<double>() / 10'000'000.0 + 0.5);
    }
    items.push_back(std::move(item));
  }
  return items;
}

// ---- client -----------------------------------------------------------------

JellyfinClient::JellyfinClient(JellyfinAuth auth, JellyfinTransport transport, double timeout)
    : auth_(std::move(auth)),
      transport_(transport ? std::move(transport) : default_transport()),
      timeout_(timeout) {}

JellyfinAuth JellyfinClient::sign_in(const std::string& server_url, const std::string& user,
                                     const std::string& password, const std::string& device_id,
                                     JellyfinTransport transport, double timeout) {
  if (!transport) {
    transport = default_transport();
  }
  JellyfinAuth auth;
  auth.server_url = normalize_jellyfin_url(server_url);
  auth.device_id = device_id.empty() ? new_jellyfin_device_id() : device_id;
  if (trim(user).empty()) {
    throw JellyfinError("Enter your Jellyfin username.");
  }
  TV_LOG_INFO(log::kJellyfin, "Signing in to {} as '{}'", auth.server_url, trim(user));

  HttpRequest request;
  request.method = "POST";
  request.url = auth.server_url + "/Users/AuthenticateByName";
  request.headers = {"Authorization: " + jellyfin_auth_value(auth.device_id)};
  request.body = json{{"Username", trim(user)}, {"Pw", password}}.dump();
  request.timeout = timeout;
  request.service = &jellyfin_http_service();
  const json reply = translate([&] { return transport(request); },
                               "Jellyfin rejected the sign-in. Check the username and password.");
  if (!reply.is_object() || !reply.contains("User") || !reply["User"].is_object()) {
    throw JellyfinError("Jellyfin sent an unexpected sign-in reply.");
  }
  auth.access_token = str(reply, "AccessToken");
  auth.user_id = str(reply["User"], "Id");
  auth.user_name = str(reply["User"], "Name");
  if (auth.access_token.empty() || auth.user_id.empty()) {
    throw JellyfinError("Jellyfin sent an unexpected sign-in reply.");
  }

  // Server name for display; harmless if it fails.
  try {
    HttpRequest info;
    info.url = auth.server_url + "/System/Info/Public";
    info.timeout = timeout;
    info.service = &jellyfin_http_service();
    const json data = transport(info);
    if (data.is_object()) {
      auth.server_name = str(data, "ServerName");
    }
  } catch (const std::exception& exc) {
    TV_LOG_DEBUG(log::kJellyfin, "Server name lookup failed: {}", log::describe(exc));
  }
  TV_LOG_INFO(log::kJellyfin, "Signed in to Jellyfin '{}' as '{}'", auth.server_name,
              auth.user_name);
  return auth;
}

json JellyfinClient::get(const std::string& path_and_query) const {
  if (!auth_.signed_in()) {
    throw JellyfinError("Not signed in to Jellyfin. Use Settings → Manage Connections… (Jellyfin)", false,
                        true);
  }
  HttpRequest request;
  request.url = auth_.server_url + path_and_query;
  request.headers = {"Authorization: " + jellyfin_auth_value(auth_.device_id, auth_.access_token)};
  request.timeout = timeout_;
  request.max_bytes = kJellyfinMaxResponseBytes;
  request.service = &jellyfin_http_service();
  return translate([&] { return transport_(request); }, kSessionExpired);
}

std::vector<JellyfinItem> JellyfinClient::items(const std::string& query) const {
  return parse_jellyfin_items(
      get("/Items?userId=" + url_encode(auth_.user_id) + "&" + kItemQuery + "&" + query));
}

std::vector<std::string> JellyfinClient::movie_genres() const {
  const json data = get("/Genres?userId=" + url_encode(auth_.user_id) +
                        "&IncludeItemTypes=Movie&Recursive=true&SortBy=SortName"
                        "&EnableImages=false");
  std::vector<std::string> names;
  for (const auto& item : parse_jellyfin_items(data)) {
    if (!item.name.empty()) {
      names.push_back(item.name);
    }
  }
  return names;
}

std::vector<JellyfinItem> JellyfinClient::series(const std::string& genre) const {
  return items("IncludeItemTypes=Series" +
               (genre.empty() ? std::string() : "&Genres=" + url_encode(genre)));
}

std::vector<JellyfinItem> JellyfinClient::movies(const std::string& genre) const {
  return items("IncludeItemTypes=Movie" +
               (genre.empty() ? std::string() : "&Genres=" + url_encode(genre)));
}

std::vector<JellyfinItem> JellyfinClient::collections() const {
  return items("IncludeItemTypes=BoxSet,Playlist");
}

std::vector<JellyfinItem> JellyfinClient::children(const std::string& parent_id) const {
  return parse_jellyfin_items(get(
      "/Items?userId=" + url_encode(auth_.user_id) + "&ParentId=" + url_encode(parent_id) +
      "&EnableImages=false&EnableUserData=false&Fields=Overview,RecursiveItemCount"));
}

std::vector<JellyfinItem> JellyfinClient::items_by_id(const std::vector<std::string>& ids) const {
  std::vector<JellyfinItem> out;
  constexpr size_t kBatch = 100;
  for (size_t i = 0; i < ids.size(); i += kBatch) {
    std::string list;
    for (size_t j = i; j < std::min(ids.size(), i + kBatch); ++j) {
      list += (list.empty() ? "" : ",") + url_encode(ids[j]);
    }
    auto batch = parse_jellyfin_items(
        get("/Items?userId=" + url_encode(auth_.user_id) + "&Ids=" + list +
            "&EnableImages=false&EnableUserData=false&Fields=Overview,RecursiveItemCount"));
    out.insert(out.end(), batch.begin(), batch.end());
  }
  return out;
}

std::vector<JellyfinItem> JellyfinClient::episodes(const std::string& series_id) const {
  auto list = parse_jellyfin_items(
      get("/Shows/" + url_encode(series_id) + "/Episodes?userId=" + url_encode(auth_.user_id) +
          "&IsMissing=false&EnableImages=false&EnableUserData=false&Fields=Overview"));
  list.erase(std::remove_if(list.begin(), list.end(),
                            [](const JellyfinItem& e) { return e.season == 0; }),
             list.end());
  std::stable_sort(list.begin(), list.end(), [](const JellyfinItem& a, const JellyfinItem& b) {
    return std::tie(a.season, a.episode) < std::tie(b.season, b.episode);
  });
  return list;
}

std::string JellyfinClient::stream_url(const std::string& item_id) const {
  return auth_.server_url + "/Videos/" + url_encode(item_id) + "/stream?static=true";
}

std::vector<std::string> JellyfinClient::stream_headers() const {
  return {"Authorization: " + jellyfin_auth_value(auth_.device_id, auth_.access_token)};
}

void JellyfinClient::sign_out() const {
  if (!auth_.signed_in()) {
    return;
  }
  try {
    HttpRequest request;
    request.method = "POST";
    request.url = auth_.server_url + "/Sessions/Logout";
    request.headers = {"Authorization: " +
                       jellyfin_auth_value(auth_.device_id, auth_.access_token)};
    request.body = "{}";
    request.timeout = std::min(timeout_, 5.0);
    request.allow_empty = true;
    request.service = &jellyfin_http_service();
    transport_(request);
    TV_LOG_INFO(log::kJellyfin, "Signed out of Jellyfin");
  } catch (const std::exception& exc) {
    TV_LOG_WARN(log::kJellyfin, "Sign-out request failed: {}", log::describe(exc));
  }
}

}  // namespace tv
