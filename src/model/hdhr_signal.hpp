#pragma once

// Per-channel reception from the HDHomeRun: values recorded at the last
// channel scan (lineup.json) and live values for tuned channels (status.json).

#include "model/hdhomerun.hpp"

#include <map>
#include <string>

namespace tv {

struct SignalReading {
  int strength = 0;  // 0-100
  int quality = 0;   // 0-100
  bool live = false;  // from a tuner right now, not the last scan
};

/** Readings keyed by guide number ("2.1"). */
using SignalByNumber = std::map<std::string, SignalReading>;

enum class SignalBars { None, Weak, Ok, Good, Excellent };

/** From the lower of strength and quality: >=90, >=80, >=70, >=50, else None. */
SignalBars bars_for(const SignalReading& reading);

/** Traffic-light colour of the channel's signal dot. */
enum class SignalColor { Good, Mid, Bad };

/** Excellent/Good -> Good (green), Ok -> Mid (yellow), Weak/None -> Bad (red). */
SignalColor color_for(SignalBars bars);

/** "Signal 85% · Quality 79% (last scan)" / "(live)". */
std::string signal_tooltip(const SignalReading& reading);

/** Tooltip for an HDHomeRun channel with no status from the device. */
std::string no_signal_tooltip();

/** Live readings from status.json, keyed by the tuned channel's number. */
SignalByNumber parse_tuner_status(const nlohmann::json& payload);

/** Scan readings for every channel in the device's lineup. Blocking. */
SignalByNumber fetch_scan_signals(const std::string& device_base,
                                  double timeout = kHdhrDefaultTimeout,
                                  const JsonGetter& getter = {});

/** Live readings from <device_base>/status.json. Blocking. */
SignalByNumber fetch_live_signals(const std::string& device_base,
                                  double timeout = 3.0,
                                  const JsonGetter& getter = {});

}  // namespace tv
