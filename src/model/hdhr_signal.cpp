#include "model/hdhr_signal.hpp"

#include "infra/log.hpp"

#include <algorithm>

namespace tv {
namespace {

std::optional<int> percent(const nlohmann::json& obj, const char* key) {
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_number()) {
    return std::nullopt;
  }
  return std::clamp(it->get<int>(), 0, 100);
}

JsonGetter getter_or_default(const JsonGetter& getter) {
  return getter ? getter : JsonGetter([](const std::string& url, double t) {
    return http_get_json(url, t);
  });
}

}  // namespace

SignalBars bars_for(const SignalReading& reading) {
  const int level = std::min(reading.strength, reading.quality);
  if (level >= 90) return SignalBars::Excellent;
  if (level >= 80) return SignalBars::Good;
  if (level >= 70) return SignalBars::Ok;
  if (level >= 50) return SignalBars::Weak;
  return SignalBars::None;
}

SignalColor color_for(SignalBars bars) {
  switch (bars) {
    case SignalBars::Excellent:
    case SignalBars::Good:
      return SignalColor::Good;
    case SignalBars::Ok:
      return SignalColor::Mid;
    case SignalBars::Weak:
    case SignalBars::None:
      break;
  }
  return SignalColor::Bad;
}

std::string signal_tooltip(const SignalReading& reading) {
  return "Signal " + std::to_string(reading.strength) + "% · Quality " +
         std::to_string(reading.quality) + "% " +
         (reading.live ? "(live)" : "(last scan)");
}

std::string no_signal_tooltip() {
  return "No signal (the HDHomeRun reports no status for this channel)";
}

SignalByNumber parse_tuner_status(const nlohmann::json& payload) {
  SignalByNumber out;
  if (!payload.is_array()) {
    throw HdhrError("The HDHomeRun returned an unexpected tuner status.");
  }
  for (const auto& tuner : payload) {
    if (!tuner.is_object()) {
      continue;
    }
    // get_ptr is null unless VctNumber is a string; reading it through a
    // pointer (rather than get<std::string>() on the iterator) also keeps
    // GCC's -Wnull-dereference quiet in optimised builds.
    const auto it = tuner.find("VctNumber");
    const std::string* number =
        it == tuner.end() ? nullptr : it->get_ptr<const std::string*>();
    const auto strength = percent(tuner, "SignalStrengthPercent");
    const auto quality = percent(tuner, "SignalQualityPercent");
    if (number == nullptr || number->empty() || !strength || !quality) {
      continue;  // idle tuner
    }
    out[*number] = SignalReading{*strength, *quality, true};
  }
  return out;
}

SignalByNumber fetch_scan_signals(const std::string& device_base, double timeout,
                                  const JsonGetter& getter) {
  SignalByNumber out;
  for (const auto& channel :
       fetch_lineup(device_base, timeout, getter_or_default(getter))) {
    if (channel.guide_number.empty() ||
        (!channel.signal_strength && !channel.signal_quality)) {
      continue;
    }
    // If the device reports only one value, use it for both. (Never
    // dereference an optional that may be empty: value_or evaluates eagerly.)
    const int strength = channel.signal_strength ? *channel.signal_strength
                                                 : *channel.signal_quality;
    const int quality = channel.signal_quality ? *channel.signal_quality : strength;
    out[channel.guide_number] = SignalReading{strength, quality, false};
  }
  TV_LOG_DEBUG(log::kHdhr, "Scan signal levels for {} channel(s) from {}",
               out.size(), device_base);
  return out;
}

SignalByNumber fetch_live_signals(const std::string& device_base, double timeout,
                                  const JsonGetter& getter) {
  return parse_tuner_status(
      getter_or_default(getter)(device_base + "/status.json", timeout));
}

}  // namespace tv
