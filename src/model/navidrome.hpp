#pragma once

// Client for a Navidrome music server over the Subsonic API: sign-in,
// browsing the library for the music-channel wizard, and stream and cover
// URLs.
//
// Subsonic authenticates every request with query parameters: the user name,
// a random salt, and token = md5(password + salt). Only the salt and token
// are kept (never the password). They work like a password for this API, so
// they are stored owner-only, logged URLs have every query value masked,
// and stream URLs are built when played and never written to channel files.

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

constexpr double kNavidromeTimeout = 15.0;
constexpr std::uint16_t kNavidromeDefaultPort = 4533;
constexpr size_t kNavidromeMaxResponseBytes = 64u << 20;
/** Subsonic API version we speak (Navidrome supports it). */
constexpr const char* kSubsonicApiVersion = "1.16.1";

class NavidromeError : public std::runtime_error {
 public:
  explicit NavidromeError(std::string message, bool connectivity = false,
                          bool unauthorized = false);
  /** The server could not be reached at all. */
  bool connectivity() const { return connectivity_; }
  /** The server rejected the user or token (Subsonic errors 40, 41, 50). */
  bool unauthorized() const { return unauthorized_; }

 private:
  bool connectivity_;
  bool unauthorized_;
};

struct NavidromeAuth {
  std::string server_url;   // "http://192.168.1.40:4533"
  std::string server_name;  // "Navidrome 0.55.2" (best effort)
  std::string user;
  std::string salt;
  std::string token;  // md5(password + salt)

  bool signed_in() const { return !server_url.empty() && !user.empty() && !token.empty(); }
};

/** Missing or damaged file gives an empty NavidromeAuth. */
NavidromeAuth load_navidrome_auth(const std::filesystem::path& path = {});
/** Atomic, owner-only (0600). Throws std::system_error on failure. */
void save_navidrome_auth(const NavidromeAuth& auth, const std::filesystem::path& path = {});

/**
 * "192.168.1.40" -> "http://192.168.1.40:4533"; keeps an explicit scheme,
 * port and base path. Strips a pasted web-app path ("/app/#/album/…").
 * Throws NavidromeError for anything that is not an http(s) address.
 */
std::string normalize_navidrome_url(const std::string& input);

/** Performs one HTTP request (tests substitute their own). */
using NavidromeTransport = std::function<nlohmann::json(const HttpRequest&)>;

/** A server found on the local network. */
struct NavidromeServer {
  std::string name;     // "Navidrome 0.55.2"
  std::string address;  // "http://192.168.1.40:4533"
  /** "Navidrome 0.55.2 · http://192.168.1.40:4533" */
  std::string label() const;
};

/**
 * Asks `base_url` for an unauthenticated ping. Any Subsonic answer (even
 * "missing credentials") identifies a server; nullopt otherwise. Blocking;
 * never throws. No credentials are sent.
 */
std::optional<NavidromeServer> probe_navidrome(const std::string& base_url,
                                               NavidromeTransport transport = {},
                                               double timeout = 2.0);

using NavidromeProbe = std::function<std::optional<NavidromeServer>(const std::string& base_url)>;

/**
 * Navidrome has no discovery protocol, so this tries its default port (4533)
 * on every address of the local subnets (see lan_hosts()) and pings the ones
 * that answer. Blocking, a few seconds at most; LAN addresses first.
 */
std::vector<NavidromeServer> discover_navidrome_servers(double timeout = 1.0);
/** As above for the given hosts and port; `probe` defaults to probe_navidrome (tests). */
std::vector<NavidromeServer> discover_navidrome_servers(const std::vector<std::string>& hosts,
                                                        std::uint16_t port, double timeout,
                                                        const NavidromeProbe& probe = {});

/** A playlist, artist, album or genre, as listed in the wizard. */
struct NavidromeEntry {
  std::string id;  // the genre's name for genres
  std::string name;
  std::string artist;  // albums
  int year = 0;        // albums
  int song_count = -1;
  int album_count = -1;
  std::int64_t duration = 0;  // seconds; playlists and albums
};

struct NavidromeSong {
  std::string id;
  std::string title;
  std::string artist;
  std::string album;
  std::string album_id;
  std::string cover_art;  // id for getCoverArt
  int track = 0;
  int disc = 0;
  int year = 0;
  std::int64_t duration = 0;  // seconds; > 0
};

/** Songs of a reply's song list; entries without an id or duration skipped. */
std::vector<NavidromeSong> parse_navidrome_songs(const nlohmann::json& songs);

class NavidromeClient {
 public:
  explicit NavidromeClient(NavidromeAuth auth, NavidromeTransport transport = {},
                           double timeout = kNavidromeTimeout);

  /**
   * Checks the credentials with ping and returns the auth to save (a fresh
   * salt and token; the password is not kept). Blocking. Throws
   * NavidromeError; unauthorized() means wrong credentials.
   */
  static NavidromeAuth sign_in(const std::string& server_url, const std::string& user,
                               const std::string& password, NavidromeTransport transport = {},
                               double timeout = kNavidromeTimeout);

  const NavidromeAuth& auth() const { return auth_; }

  std::vector<NavidromeEntry> playlists() const;
  std::vector<NavidromeEntry> artists() const;
  std::vector<NavidromeEntry> albums() const;  // by name, all pages
  std::vector<NavidromeEntry> genres() const;

  std::vector<NavidromeSong> playlist_songs(const std::string& playlist_id) const;
  /** An artist's albums by year, each in disc/track order. */
  std::vector<NavidromeSong> artist_songs(const std::string& artist_id) const;
  std::vector<NavidromeSong> album_songs(const std::string& album_id) const;
  std::vector<NavidromeSong> genre_songs(const std::string& genre) const;
  /** One song; throws NavidromeError (not unauthorized) when it is gone. */
  NavidromeSong song(const std::string& song_id) const;

  /** Original file, no transcoding (so mpv can start mid-song). Has credentials. */
  std::string stream_url(const std::string& song_id) const;
  /** Album cover, 600 px. Has credentials. Empty for an empty id. */
  std::string cover_url(const std::string& cover_art_id) const;

 private:
  /**
   * GETs /rest/<method>.view and returns its "subsonic-response" object.
   * `rejected` is the message for refused credentials (null: session expired).
   */
  nlohmann::json call(const std::string& method, const std::string& params = {},
                      const char* rejected = nullptr) const;
  std::string rest_url(const std::string& method, const std::string& params) const;

  NavidromeAuth auth_;
  NavidromeTransport transport_;
  double timeout_;
};

}  // namespace tv
