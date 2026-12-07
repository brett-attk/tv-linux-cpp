#pragma once

#include "infra/background.hpp"
#include "infra/ordered_writer.hpp"
#include "model/channel.hpp"
#include "model/hdhr_guide.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <sigc++/connection.h>

namespace tv {

/**
 * Keeps now/next listings for HDHomeRun channels. Listings are saved to disk
 * and reused while they still cover the current time; the online guide is
 * only downloaded for a device whose saved listings are missing or run out
 * within kGuideRefreshMargin (checked every tick, so also after suspend).
 * Failed downloads are retried no sooner than `retry_seconds` apart.
 * A device is only ever downloaded for if `may_share_device` agrees: the
 * request sends its DeviceAuth code (which identifies it) to SiliconDust.
 *
 * Runs on the UI thread; downloads and cache writes run in the background
 * (infra/background.hpp), so nothing here blocks the main loop.
 */
class GuideController {
 public:
  struct Deps {
    /** Channel row: one-line summary and tooltip ("" clears). */
    std::function<void(const std::string& channel_id, const std::string& line,
                       const std::string& tooltip)>
        show_channel;
    /** Playback bar: details of the playing channel's show ("" clears). */
    std::function<void(const std::string& details)> show_playing;
    /** Downloads a device's guide. Runs on a worker thread; may throw. */
    std::function<GuideByNumber(const std::string& device_base)> fetch;
    /** Has the user agreed to share this device's ID? Unset: always yes. */
    std::function<bool(const std::string& device_base)> may_share_device;
    /** Where listings are saved between runs; empty disables the cache. */
    std::filesystem::path cache_file;
    /** Unix seconds; injectable for tests. */
    std::function<std::int64_t()> clock;
    std::chrono::milliseconds tick{std::chrono::seconds(60)};
    std::int64_t retry_seconds = 10 * 60;
  };

  /** Production wiring: fetch_guide, the XDG cache file and the system clock. */
  static Deps default_deps();

  GuideController(Deps deps, bool enabled);
  ~GuideController();

  GuideController(const GuideController&) = delete;
  GuideController& operator=(const GuideController&) = delete;

  /** Call after every channel list rebuild. */
  void set_channels(std::vector<Channel> channels);
  void set_playing(const std::optional<Channel>& channel);
  /** Downloads every device's guide now, ignoring the cache and retry wait. */
  void refresh_now();
  /** Call after the user changes a device's consent: downloads if now allowed. */
  void consent_changed();

  bool fetching() const { return fetching_; }
  /** Saved listings for a channel URL that overlap [from, to) (guide grid). */
  std::vector<GuideProgram> programs(const std::string& url, std::int64_t from,
                                     std::int64_t to) const;

 private:
  /** HDHomeRun devices in the channel list that may be downloaded for. */
  std::set<std::string> devices() const;
  std::set<std::string> stale_devices(std::int64_t now) const;
  void refresh(bool force = false);
  void on_cache_loaded(GuideByDevice guides);
  void on_fetched(GuideByDevice guides);
  void save_cache();
  void apply();
  NowNext lookup(const std::string& url, std::int64_t now) const;

  Deps deps_;
  bool enabled_;
  std::vector<Channel> channels_;
  std::optional<Channel> playing_;
  GuideByDevice guides_;
  std::map<std::string, std::int64_t> last_attempt_;  // by device
  mutable std::set<std::string> told_no_consent_;  // logged once per device
  bool fetching_ = false;
  bool refetch_after_ = false;
  bool force_after_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();
  OrderedWriter writer_;
  sigc::connection tick_;
};

}  // namespace tv
