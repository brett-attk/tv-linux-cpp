#pragma once

// Application logging, built on spdlog.
//
// Log through the TV_LOG_* macros with a component name and an fmt-style
// format string:
//
//   TV_LOG_INFO("hdhr", "Fetched {} channel(s) from {}", n, url);
//
// Each component gets its own named logger, so levels can be tuned per area
// (TV_CPP_LOG=info,mpv=trace). Messages below the active level are kept in a
// small in-memory backtrace and written out just before the next ERROR, so
// failures come with the debug context that led up to them.

#include <cstddef>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <spdlog/spdlog.h>

namespace tv::log {

namespace fs = std::filesystem;

using Level = spdlog::level::level_enum;

// Components used across the app. Any string works; these keep names
// consistent so TV_CPP_LOG overrides line up.
inline constexpr const char* kApp = "app";
inline constexpr const char* kUi = "ui";
inline constexpr const char* kPresenter = "presenter";
inline constexpr const char* kMpv = "mpv";        // our libmpv wrapper
inline constexpr const char* kLibMpv = "libmpv";  // libmpv's own messages
inline constexpr const char* kHdhr = "hdhr";
inline constexpr const char* kNet = "net";
inline constexpr const char* kJellyfin = "jellyfin";
inline constexpr const char* kNavidrome = "navidrome";
inline constexpr const char* kVirtual = "virtual";  // virtual channels
inline constexpr const char* kStore = "store";
inline constexpr const char* kSettings = "settings";
inline constexpr const char* kTheme = "theme";
inline constexpr const char* kPerf = "perf";
inline constexpr const char* kGtk = "gtk";

inline constexpr Level kDefaultLevel = Level::info;

/** A parsed level specification such as "info,mpv=trace,hdhr=debug". */
struct LevelSpec {
  std::optional<Level> global;
  std::map<std::string, Level, std::less<>> components;

  /** Overlay `other` on top of this spec (other wins). */
  void merge(const LevelSpec& other);
  bool empty() const { return !global && components.empty(); }
};

/** "trace", "debug", "info", "warn"/"warning", "error"/"err", "critical", "off". */
std::optional<Level> parse_level(std::string_view name);

/** Parses a comma-separated spec. Throws std::invalid_argument if malformed. */
LevelSpec parse_level_spec(std::string_view spec);

/** Command-line options consumed by consume_cli_args. */
struct CliOptions {
  LevelSpec levels;
  bool verbose = false;
  std::optional<std::string> error;  // set when a flag value was invalid
};

/**
 * Removes --log-level=SPEC / --log-level SPEC and -v / --verbose from argv
 * (GApplication rejects unknown options) and returns what they asked for.
 * argv stays nullptr-terminated; argc is updated. Stops at "--".
 */
CliOptions consume_cli_args(int& argc, char** argv);

struct Config {
  /** Log file; empty means Paths::log_file(). */
  fs::path file;
  bool file_enabled = true;
  /** Colored stderr output; nullopt means "only when stderr is a TTY". */
  std::optional<bool> console;
  LevelSpec levels;
  std::size_t max_file_bytes = 5 * 1024 * 1024;
  std::size_t max_files = 5;
  /** Suppressed lines kept for the pre-ERROR backtrace; 0 disables it. */
  std::size_t backtrace_lines = 256;
  /** Extra output (tests). Uses the standard pattern. */
  std::shared_ptr<spdlog::sinks::sink> extra_sink;
};

/**
 * Configures outputs and levels. May be called again to reconfigure. Messages
 * logged before the first init are buffered and written out here.
 */
void init(const Config& config);

/** Flushes and closes outputs. Later messages are buffered until init(). */
void shutdown();

void flush();

/** The logger for a component, created on first use. Never null. */
std::shared_ptr<spdlog::logger> get(std::string_view component);

/** Active level for a component (its override, else the global level). */
Level level(std::string_view component);
bool enabled(std::string_view component, Level level);

void set_level(Level level);
void set_level(std::string_view component, Level level);

/** Path of the active log file (Paths::log_file() before init). */
fs::path file_path();

/**
 * Masks credentials in free text. Every logged message passes through this
 * before it is buffered, kept for the backtrace or written, so call sites
 * (and libmpv/libcurl/GLib output) may log URLs as-is. For each URL it masks
 * userinfo (user:pass@), every query value, the fragment and the user/password
 * path segments of Xtream-style IPTV URLs (/live/USER/PASS/...); it also masks
 * the value of Authorization, Proxy-Authorization, Cookie and Set-Cookie
 * headers, query strings without a scheme ("/path?key=value"), "user:pass@host"
 * without a scheme, and values of credential-like keys (DeviceAuth, password,
 * token, AccessToken, Pw, secret, api_key, ...) written as key=value, key: value or JSON.
 * Replaced text becomes "***".
 */
std::string redact(std::string_view text);

/** "message [exception type]" with the type name demangled. */
std::string describe(const std::exception& exc);

/** Names the calling thread for the log line (max 15 chars on Linux). */
void set_thread_name(const char* name);

/**
 * Installs a std::terminate handler that logs the active exception, writes
 * the backtrace and flushes before aborting.
 */
void install_terminate_handler();

}  // namespace tv::log

// Call-site macros: the logger is looked up once per call site, the message is
// only formatted when it will be written or kept for the backtrace, and the
// file/line are recorded.
#define TV_LOG_AT(lvl, component, ...)                                      \
  do {                                                                      \
    static ::spdlog::logger* const tv_log_logger_ =                         \
        ::tv::log::get(component).get();                                    \
    if (tv_log_logger_->should_log(lvl)) {                                  \
      tv_log_logger_->log(                                                  \
          ::spdlog::source_loc{__FILE__, __LINE__, SPDLOG_FUNCTION}, lvl,   \
          __VA_ARGS__);                                                     \
    }                                                                       \
  } while (false)

#define TV_LOG_TRACE(component, ...) \
  TV_LOG_AT(::spdlog::level::trace, component, __VA_ARGS__)
#define TV_LOG_DEBUG(component, ...) \
  TV_LOG_AT(::spdlog::level::debug, component, __VA_ARGS__)
#define TV_LOG_INFO(component, ...) \
  TV_LOG_AT(::spdlog::level::info, component, __VA_ARGS__)
#define TV_LOG_WARN(component, ...) \
  TV_LOG_AT(::spdlog::level::warn, component, __VA_ARGS__)
#define TV_LOG_ERROR(component, ...) \
  TV_LOG_AT(::spdlog::level::err, component, __VA_ARGS__)
#define TV_LOG_CRITICAL(component, ...) \
  TV_LOG_AT(::spdlog::level::critical, component, __VA_ARGS__)
