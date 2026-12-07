#include "model/settings.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"

#include <fstream>

#include <nlohmann/json.hpp>

namespace tv {
namespace {
using json = nlohmann::json;
}  // namespace

bool AppSettings::guide_consent_for(const std::string& device_base) const {
  const auto it = guide_consent.find(device_base);
  return it != guide_consent.end() && it->second;
}

AppSettings AppSettings::load(const fs::path& path_arg) {
  const fs::path path = path_arg.empty() ? Paths::settings_file() : path_arg;
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    AppSettings settings;
    TV_LOG_INFO(log::kSettings, "No settings at {}; writing defaults",
                path.string());
    try {
      settings.save(path);
    } catch (const std::exception& exc) {
      TV_LOG_ERROR(log::kSettings, "Failed to create default settings: {}",
                   log::describe(exc));
    }
    return settings;
  }
  try {
    std::ifstream in(path);
    if (!in) {
      return AppSettings{};
    }
    json data;
    in >> data;
    if (!data.is_object()) {
      TV_LOG_ERROR(log::kSettings,
                   "Settings file {} is not a JSON object; using defaults",
                   path.string());
      return AppSettings{};
    }
    AppSettings settings;
    settings.osc_enabled = data.value("osc_enabled", true);
    settings.guide_enabled = data.value("guide_enabled", true);
    if (const auto it = data.find("guide_consent"); it != data.end() && it->is_object()) {
      for (const auto& [device, agreed] : it->items()) {
        if (agreed.is_boolean() && !device.empty()) {
          settings.guide_consent[device] = agreed.get<bool>();
        }
      }
    }
    TV_LOG_DEBUG(log::kSettings,
                 "Loaded settings from {} (osc_enabled={}, guide_enabled={})",
                 path.string(), settings.osc_enabled, settings.guide_enabled);
    return settings;
  } catch (const std::exception& exc) {
    TV_LOG_ERROR(log::kSettings, "Failed to load settings from {}: {}",
                 path.string(), log::describe(exc));
    return AppSettings{};
  }
}

void AppSettings::save(const fs::path& path_arg) const {
  const fs::path path = path_arg.empty() ? Paths::settings_file() : path_arg;
  try {
    fs::create_directories(path.parent_path());
    json payload{{"osc_enabled", osc_enabled},
                 {"guide_enabled", guide_enabled},
                 {"guide_consent", guide_consent}};
    const fs::path tmp = path.string() + ".tmp";
    {
      std::ofstream out(tmp);
      if (!out) {
        throw std::system_error(errno, std::generic_category(),
                                "Failed to write settings temp file");
      }
      out << payload.dump(2) << '\n';
    }
    fs::rename(tmp, path);
  } catch (const fs::filesystem_error& exc) {
    TV_LOG_ERROR(log::kSettings, "Failed to save settings: {}",
                 log::describe(exc));
    throw std::system_error(exc.code(), exc.what());
  } catch (const std::system_error&) {
    TV_LOG_ERROR(log::kSettings, "Failed to save settings to {}",
                 path.string());
    throw;
  }
}

}  // namespace tv
