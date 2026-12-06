#pragma once

#include <string>

namespace tv {

struct Channel {
  std::string name;
  std::string url;
  std::string id;
  bool favorite = false;
};

/** URL scheme of virtual video (Jellyfin-scheduled) channels: "tvcpp-virtual:<vid>". */
inline constexpr const char* kVirtualScheme = "tvcpp-virtual:";
/** URL scheme of virtual music (Navidrome-scheduled) channels: "tvcpp-music:<vid>". */
inline constexpr const char* kMusicScheme = "tvcpp-music:";

inline bool is_music_url(const std::string& url) { return url.rfind(kMusicScheme, 0) == 0; }

/** Any scheduled channel, video or music. */
inline bool is_virtual_url(const std::string& url) {
  return url.rfind(kVirtualScheme, 0) == 0 || is_music_url(url);
}

inline bool is_virtual(const Channel& channel) { return is_virtual_url(channel.url); }
inline bool is_music(const Channel& channel) { return is_music_url(channel.url); }

/** "" for ordinary channels. */
inline std::string virtual_id(const Channel& channel) {
  if (is_music(channel)) {
    return channel.url.substr(std::string(kMusicScheme).size());
  }
  return is_virtual(channel) ? channel.url.substr(std::string(kVirtualScheme).size())
                             : std::string();
}

inline std::string virtual_url(const std::string& vid) { return kVirtualScheme + vid; }
inline std::string music_url(const std::string& vid) { return kMusicScheme + vid; }

}  // namespace tv
