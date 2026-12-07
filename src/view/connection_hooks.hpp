#pragma once

#include "model/hdhomerun.hpp"
#include "view/connection_panel.hpp"

#include <functional>
#include <string>
#include <vector>

namespace tv {

/**
 * The network access behind Settings → Manage Connections…. Empty members
 * mean the real thing (LAN discovery, the tuner's lineup.json); the UI tests
 * replace them so they never touch the network.
 */
struct ConnectionHooks {
  using Discover = std::function<std::vector<ConnectionPanel::Server>()>;
  Discover discover_tuners;
  std::function<std::vector<HdhrChannel>(const std::string& device_url)> fetch_lineup;
  Discover discover_jellyfin;
  Discover discover_navidrome;
};

}  // namespace tv
