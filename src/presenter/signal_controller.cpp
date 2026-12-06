#include "presenter/signal_controller.hpp"

#include "infra/log.hpp"
#include "model/hdhr_guide.hpp"

#include <algorithm>

#include <glibmm/main.h>

namespace tv {

SignalController::Deps SignalController::default_deps() {
  Deps deps;
  deps.fetch_scan = [](const std::string& device) { return fetch_scan_signals(device); };
  deps.fetch_live = [](const std::string& device) { return fetch_live_signals(device); };
  return deps;
}

SignalController::SignalController(Deps deps) : deps_(std::move(deps)) {}

SignalController::~SignalController() {
  life_->end();  // in-flight requests finish in the background, unseen
  scan_timer_.disconnect();
  live_timer_.disconnect();
}

std::set<std::string> SignalController::devices() const {
  std::set<std::string> out;
  for (const auto& channel : channels_) {
    if (auto ref = parse_stream_url(channel.url)) {
      out.insert(ref->device_base);
    }
  }
  return out;
}

void SignalController::set_channels(std::vector<Channel> channels) {
  channels_ = std::move(channels);
  const auto current = devices();
  if (std::any_of(current.begin(), current.end(), [this](const std::string& d) {
        return fetched_devices_.count(d) == 0;
      })) {
    refresh_scan();
  }
  apply();
}

void SignalController::set_playing(const std::optional<Channel>& channel) {
  std::optional<std::string> device;
  if (channel) {
    if (auto ref = parse_stream_url(channel->url)) {
      device = ref->device_base;
    }
  }
  if (device != live_device_) {
    live_device_ = device;
    live_.clear();  // fall back to scan levels until the next poll
    update_live_polling();
    apply();
  }
}

void SignalController::refresh_now() {
  refresh_scan();  // queues another pass if one is running
  poll_live();     // no-op unless an HDHomeRun channel is playing
}

void SignalController::refresh_scan() {
  if (!deps_.fetch_scan) {
    return;
  }
  if (scanning_) {
    rescan_after_ = true;
    return;
  }
  auto targets = devices();
  fetched_devices_.insert(targets.begin(), targets.end());
  if (targets.empty()) {
    return;
  }
  scanning_ = true;
  scan_timer_.disconnect();
  bg::run("signal-scan", [life = life_, fetch = deps_.fetch_scan, targets, this] {
    std::map<std::string, SignalByNumber> scans;
    bool any_failed = false;
    for (const auto& device : targets) {
      try {
        scans[device] = fetch(device);
      } catch (const std::exception& exc) {
        any_failed = true;
        TV_LOG_WARN(log::kHdhr, "Could not read signal levels from {}: {}",
                    device, exc.what());
      }
    }
    bg::post(life, [this, targets, scans = std::move(scans), any_failed]() mutable {
      on_scan(targets, std::move(scans), any_failed);
    });
  });
}

void SignalController::on_scan(const std::set<std::string>& targets,
                               std::map<std::string, SignalByNumber> scans,
                               bool any_failed) {
  scanning_ = false;
  scan_done_.insert(targets.begin(), targets.end());
  for (auto& [device, levels] : scans) {
    scan_[device] = std::move(levels);  // failed devices keep old levels
  }
  apply();
  if (rescan_after_) {
    rescan_after_ = false;
    refresh_scan();
    return;
  }
  scan_timer_ = Glib::signal_timeout().connect(
      [this] {
        refresh_scan();
        return false;
      },
      static_cast<unsigned int>(
          (any_failed ? deps_.scan_retry : deps_.scan_refresh).count()));
}

void SignalController::update_live_polling() {
  live_timer_.disconnect();
  if (!live_device_) {
    return;
  }
  poll_live();
  live_timer_ = Glib::signal_timeout().connect(
      [this] {
        poll_live();
        return true;
      },
      static_cast<unsigned int>(deps_.live_poll.count()));
}

void SignalController::poll_live() {
  if (polling_ || !live_device_ || !deps_.fetch_live) {
    return;  // previous poll still running, or nothing to poll
  }
  polling_ = true;
  bg::run("signal-live",
          [life = life_, fetch = deps_.fetch_live, device = *live_device_, this] {
            std::optional<SignalByNumber> live;
            try {
              live = fetch(device);
            } catch (const std::exception& exc) {
              TV_LOG_DEBUG(log::kHdhr, "Could not read tuner status from {}: {}",
                           device, exc.what());
            }
            bg::post(life, [this, device, live = std::move(live)] {
              on_live(device, live);
            });
          });
}

void SignalController::on_live(const std::string& device,
                               std::optional<SignalByNumber> live) {
  polling_ = false;
  if (device != live_device_) {
    return;  // playback moved on
  }
  if (live) {
    live_[device] = std::move(*live);
  } else {
    live_.erase(device);
  }
  apply();
}

void SignalController::apply() {
  if (!deps_.show) {
    return;
  }
  for (const auto& channel : channels_) {
    const auto ref = parse_stream_url(channel.url);
    std::optional<SignalReading> reading;
    if (ref) {
      if (auto dev = live_.find(ref->device_base); dev != live_.end()) {
        if (auto it = dev->second.find(ref->guide_number); it != dev->second.end()) {
          reading = it->second;
        }
      }
      if (!reading) {
        if (auto dev = scan_.find(ref->device_base); dev != scan_.end()) {
          if (auto it = dev->second.find(ref->guide_number); it != dev->second.end()) {
            reading = it->second;
          }
        }
      }
    }
    if (!reading) {
      if (ref && scan_done_.count(ref->device_base)) {
        // HDHomeRun channel with no status: the device has no levels for it
        // (never locked during the scan) or could not be reached.
        deps_.show(channel.id, color_for(SignalBars::None), no_signal_tooltip(),
                   false);
      } else {
        deps_.show(channel.id, std::nullopt, "", false);  // not HDHomeRun, or loading
      }
      continue;
    }
    const SignalBars bars = bars_for(*reading);
    deps_.show(channel.id, color_for(bars), signal_tooltip(*reading), reading->live);
  }
}

}  // namespace tv
