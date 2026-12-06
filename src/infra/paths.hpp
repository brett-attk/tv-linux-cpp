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
  // Pre-spdlog log file; no longer written, only mentioned at startup.
  static fs::path legacy_error_log_file();
};

}  // namespace tv
