#pragma once

// Client for a Jellyfin media server: sign-in, browsing the library for the
// virtual-channel wizard, and stream URLs. Only the access token returned by
// sign-in is kept (never the password); it is sent in an Authorization header
// and never placed in a URL, so it cannot end up in logs or schedule files.

#include "model/hdhomerun.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace tv {

constexpr double kJellyfinTimeout = 15.0;
constexpr std::uint16_t kJellyfinDiscoverPort = 7359;
constexpr std::uint16_t kJellyfinDefaultPort = 8096;
constexpr size_t kJellyfinMaxResponseBytes = 64u << 20;

class JellyfinError : public std::runtime_error {
 public:
  explicit JellyfinError(std::string message, bool connectivity = false,
                         bool unauthorized = false);
  /** The server could not be reached at all. */
  bool connectivity() const { return connectivity_; }
  /** The server rejected the credentials or token (HTTP 401). */
  bool unauthorized() const { return unauthorized_; }

 private:
  bool connectivity_;
  bool unauthorized_;
};

struct JellyfinAuth {
  std::string server_url;   // "http://192.168.1.40:8096"
  std::string server_name;  // "Living Room"
  std::string user_id;
  std::string user_name;
  std::string device_id;    // stable per install; identifies this app's session
  std::string access_token;

  bool signed_in() const {
    return !server_url.empty() && !user_id.empty() && !access_token.empty();
  }
};

/** Missing or damaged file gives an empty JellyfinAuth (device_id may be set). */
JellyfinAuth load_jellyfin_auth(const std::filesystem::path& path = {});
/** Atomic, owner-only (0600). Throws std::system_error on failure. */
void save_jellyfin_auth(const JellyfinAuth& auth, const std::filesystem::path& path = {});

/**
 * "192.168.1.40" -> "http://192.168.1.40:8096"; keeps an explicit scheme,
 * port and base path ("https://media.example.com/jellyfin"). Throws
 * JellyfinError for anything that is not an http(s) address.
 */
std::string normalize_jellyfin_url(const std::string& input);

/** Random 32-hex-digit id for the DeviceId field. */
std::string new_jellyfin_device_id();

/**
 * The value of the Authorization header:
 * MediaBrowser Client="Bun-Bun TV", Device="host", DeviceId="…", Version="…"[, Token="…"]
 */
std::string jellyfin_auth_value(const std::string& device_id, const std::string& token = {});

struct JellyfinServer {
  std::string id;
  std::string name;
  std::string address;  // base URL
  /** "Living Room · http://192.168.1.40:8096" */
  std::string label() const;
};

/** Parses a reply to "who is JellyfinServer?"; nullopt if it is not one. */
std::optional<JellyfinServer> parse_jellyfin_discover_reply(const std::string& payload);

/** UDP broadcast discovery on the LAN (port 7359). Blocking; sorted by name. */
std::vector<JellyfinServer> discover_jellyfin_servers(double timeout = 1.5);
std::vector<JellyfinServer> discover_jellyfin_servers(const std::vector<std::string>& targets,
                                                      std::uint16_t port, double timeout);

struct JellyfinItem {
  std::string id;
  std::string name;
  std::string type;  // Jellyfin's Type: "Series", "Movie", "Episode", "BoxSet", "Playlist", ...
  std::string series_id;
  std::string series_name;
  int season = -1;   // ParentIndexNumber
  int episode = -1;  // IndexNumber
  std::int64_t runtime = 0;  // seconds; 0 when unknown
  std::string overview;
  int year = 0;
  int child_count = 0;      // ChildCount: seasons in a series, items in a collection
  int recursive_count = -1;  // RecursiveItemCount: episodes in a series; -1 if not sent

  /** "Seinfeld S4E11 · The Contest", "Alien (1979)", or the name. */
  std::string display_title() const;
};

/** Items of an {"Items": [...]} reply (or a bare array); malformed entries skipped. */
std::vector<JellyfinItem> parse_jellyfin_items(const nlohmann::json& payload);

/** Performs one HTTP request (tests substitute their own). */
using JellyfinTransport = std::function<nlohmann::json(const HttpRequest&)>;

class JellyfinClient {
 public:
  explicit JellyfinClient(JellyfinAuth auth, JellyfinTransport transport = {},
                          double timeout = kJellyfinTimeout);

  /**
   * Signs in with a username and password and returns the auth to save
   * (server name filled in best effort). Blocking. Throws JellyfinError;
   * unauthorized() means wrong credentials.
   */
  static JellyfinAuth sign_in(const std::string& server_url, const std::string& user,
                              const std::string& password, const std::string& device_id,
                              JellyfinTransport transport = {},
                              double timeout = kJellyfinTimeout);

  const JellyfinAuth& auth() const { return auth_; }

  /** Genre names used by movies (genre channels are movie channels). */
  std::vector<std::string> movie_genres() const;
  std::vector<JellyfinItem> series(const std::string& genre = {}) const;
  std::vector<JellyfinItem> movies(const std::string& genre = {}) const;
  /** Collections (BoxSet) and playlists. */
  std::vector<JellyfinItem> collections() const;
  /** Contents of a collection or playlist. */
  std::vector<JellyfinItem> children(const std::string& parent_id) const;
  /** Items by id (any type), in no particular order; unknown ids are skipped. */
  std::vector<JellyfinItem> items_by_id(const std::vector<std::string>& ids) const;
  /** A series' episodes in season/episode order; specials and missing ones excluded. */
  std::vector<JellyfinItem> episodes(const std::string& series_id) const;

  /** Direct-play URL (no credentials in it); send stream_headers() with it. */
  std::string stream_url(const std::string& item_id) const;
  /** "Authorization: MediaBrowser …, Token=…" for mpv. */
  std::vector<std::string> stream_headers() const;

  /** Ends the session on the server. Best effort; never throws. */
  void sign_out() const;

 private:
  nlohmann::json get(const std::string& path_and_query) const;
  std::vector<JellyfinItem> items(const std::string& query) const;

  JellyfinAuth auth_;
  JellyfinTransport transport_;
  double timeout_;
};

/** Percent-encodes everything but RFC 3986 unreserved characters. */
std::string url_encode(const std::string& text);

}  // namespace tv
