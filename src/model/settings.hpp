#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace tv {

namespace fs = std::filesystem;

struct AppSettings {
  bool osc_enabled = true;
  /** Fetch now/next listings from SiliconDust's online guide. */
  bool guide_enabled = true;
  /**
   * Per HDHomeRun (device base URL, "http://192.168.1.27"): may its DeviceAuth
   * code, which identifies the tuner, be sent to SiliconDust's guide service?
   * Opt-in: a device missing here has not agreed, and gets no online guide.
   */
  std::map<std::string, bool> guide_consent;

  bool guide_consent_for(const std::string& device_base) const;

  static AppSettings load(const fs::path& path = {});
  void save(const fs::path& path = {}) const;
};

}  // namespace tv
