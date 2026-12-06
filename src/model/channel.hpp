#pragma once

#include <string>

namespace tv {

struct Channel {
  std::string name;
  std::string url;
  std::string id;
  bool favorite = false;
};

/** URL scheme of virtual (Jellyfin-scheduled) channels: "tvcpp-virtual:<vid>". */
inline constexpr const char* kVirtualScheme = "tvcpp-virtual:";

inline bool is_virtual_url(const std::string& url) {
  return url.rfind(kVirtualScheme, 0) == 0;
}

inline bool is_virtual(const Channel& channel) { return is_virtual_url(channel.url); }

/** "" for ordinary channels. */
inline std::string virtual_id(const Channel& channel) {
  return is_virtual(channel) ? channel.url.substr(std::string(kVirtualScheme).size())
                             : std::string();
}

inline std::string virtual_url(const std::string& vid) { return kVirtualScheme + vid; }

}  // namespace tv
