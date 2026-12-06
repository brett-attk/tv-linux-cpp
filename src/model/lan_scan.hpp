#pragma once

// Finding servers that do not announce themselves (no broadcast protocol):
// try one TCP port on every address of the local IPv4 subnets. Nothing
// leaves the LAN, and only the given port is touched.

#include <cstdint>
#include <string>
#include <vector>

namespace tv {

/** Local subnets larger than this many hosts are cut to the /24 around us. */
constexpr int kLanScanMaxHosts = 254;

/**
 * Every host address of each up, non-loopback IPv4 interface's subnet
 * (network and broadcast addresses excluded), our own addresses included,
 * plus 127.0.0.1. Subnets wider than /24 are limited to our /24. Sorted,
 * no duplicates.
 */
std::vector<std::string> lan_hosts();

/** The host addresses of `ip`/`prefix` as above (exposed for tests). */
std::vector<std::string> subnet_hosts(const std::string& ip, int prefix);

/**
 * Connects to `port` on every host at once (non-blocking) and returns those
 * that accepted within `timeout` seconds, in the order given. Blocking.
 */
std::vector<std::string> tcp_scan(const std::vector<std::string>& hosts, std::uint16_t port,
                                  double timeout);

}  // namespace tv
