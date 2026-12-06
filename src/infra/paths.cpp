#include "infra/paths.hpp"

#include <cstdlib>

namespace tv {
namespace {

fs::path xdg_home(const char* env_key, const fs::path& fallback_rel) {
  if (const char* value = std::getenv(env_key)) {
    if (value[0] != '\0') {
      return fs::path(value) / "tv-cpp";
    }
  }
  const char* home = std::getenv("HOME");
  fs::path base = home ? fs::path(home) : fs::path(".");
  return base / fallback_rel / "tv-cpp";
}

}  // namespace

fs::path Paths::config_dir() {
  return xdg_home("XDG_CONFIG_HOME", ".config");
}

fs::path Paths::state_dir() {
  return xdg_home("XDG_STATE_HOME", ".local/state");
}

fs::path Paths::cache_dir() {
  return xdg_home("XDG_CACHE_HOME", ".cache");
}

fs::path Paths::guide_cache_file() {
  return cache_dir() / "guide.json";
}

fs::path Paths::jellyfin_file() {
  return config_dir() / "jellyfin.json";
}

fs::path Paths::navidrome_file() {
  return config_dir() / "navidrome.json";
}

fs::path Paths::virtual_dir() {
  return config_dir() / "virtual";
}

fs::path Paths::channels_file() {
  return config_dir() / "channels.json";
}

fs::path Paths::settings_file() {
  return config_dir() / "settings.json";
}

fs::path Paths::log_file() {
  return state_dir() / "tv-cpp.log";
}

fs::path Paths::legacy_error_log_file() {
  return state_dir() / "error.log";
}

}  // namespace tv
