#pragma once

#include "infra/background.hpp"
#include "model/channel.hpp"
#include "model/hdhr_signal.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <sigc++/connection.h>

namespace tv {

/**
 * Signal dots for HDHomeRun channels: levels from the device's last channel
 * scan (lineup.json, refreshed every `scan_refresh`) and, while one of its
 * channels is playing, live tuner levels (status.json, every `live_poll`).
 * Local requests only, all on background threads; at most one scan and one
 * live poll run at a time.
 */
class SignalController {
 public:
  struct Deps {
    /** Channel row dot: colour (nullopt hides it), tooltip, live flag. */
    std::function<void(const std::string& channel_id,
                       std::optional<SignalColor> color,
                       const std::string& tooltip, bool live)>
        show;
    /** Worker thread; may throw. */
    std::function<SignalByNumber(const std::string& device_base)> fetch_scan;
    std::function<SignalByNumber(const std::string& device_base)> fetch_live;
    std::chrono::milliseconds scan_refresh{std::chrono::minutes(30)};
    std::chrono::milliseconds scan_retry{std::chrono::minutes(5)};
    std::chrono::milliseconds live_poll{std::chrono::seconds(5)};
  };

  /** Production wiring: fetch_scan_signals / fetch_live_signals. */
  static Deps default_deps();

  explicit SignalController(Deps deps);
  ~SignalController();

  SignalController(const SignalController&) = delete;
  SignalController& operator=(const SignalController&) = delete;

  /** Call after every channel list rebuild. */
  void set_channels(std::vector<Channel> channels);
  void set_playing(const std::optional<Channel>& channel);
  /** Re-reads scan levels (and live levels if playing) now. */
  void refresh_now();

  bool scanning() const { return scanning_; }
  bool live_polling() const { return live_timer_.connected(); }

 private:
  std::set<std::string> devices() const;
  void refresh_scan();
  void on_scan(const std::set<std::string>& targets,
               std::map<std::string, SignalByNumber> scans, bool any_failed);
  void poll_live();
  void on_live(const std::string& device, std::optional<SignalByNumber> live);
  void update_live_polling();
  void apply();

  Deps deps_;
  std::vector<Channel> channels_;
  std::optional<std::string> live_device_;      // device of the playing channel
  std::map<std::string, SignalByNumber> scan_;  // by device base URL
  std::map<std::string, SignalByNumber> live_;
  std::set<std::string> fetched_devices_;
  // Devices whose scan levels have been asked for at least once (success or
  // not); until then their channels show no dot rather than "no signal".
  std::set<std::string> scan_done_;
  bool scanning_ = false;
  bool rescan_after_ = false;
  bool polling_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();
  sigc::connection scan_timer_;
  sigc::connection live_timer_;
};

}  // namespace tv
