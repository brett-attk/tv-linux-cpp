#pragma once

#include <filesystem>
#include <string>

namespace tv {

namespace fs = std::filesystem;

struct Paths {
  static fs::path config_dir();
  static fs::path state_dir();
  static fs::path cache_dir();
  static fs::path channels_file();
  static fs::path settings_file();
  static fs::path log_file();
  /** Saved TV guide listings (no credentials). */
  static fs::path guide_cache_file();
  /** Jellyfin server and access token (owner-only; never the password). */
  static fs::path jellyfin_file();
  /** Navidrome server, user and Subsonic token+salt (owner-only; never the password). */
  static fs::path navidrome_file();
  /** One <id>.json per virtual (video or music) channel: its definition and schedule. */
  static fs::path virtual_dir();
  // Pre-spdlog log file; no longer written, only mentioned at startup.
  static fs::path legacy_error_log_file();
};

}  // namespace tv
