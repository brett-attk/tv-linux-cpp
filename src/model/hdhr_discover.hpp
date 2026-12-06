#pragma once

// Local-network discovery of HDHomeRun tuners using SiliconDust's UDP
// broadcast protocol (port 65001). Nothing leaves the LAN.

#include "model/hdhomerun.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tv {

constexpr std::uint16_t kHdhrDiscoverPort = 65001;
constexpr double kHdhrDiscoverTimeout = 1.5;

struct HdhrDevice {
  std::string device_id;  // 8 hex digits, e.g. "1050A1B2"
  std::string ip;         // address the reply came from
  std::string base_url;   // e.g. "http://192.168.1.27"
  int tuner_count = 0;
  // Filled by enrich_devices() from discover.json; may stay empty.
  std::string friendly_name;
  std::string model_number;

  /** "HDHomeRun FLEX 4K · 1050A1B2 · 192.168.1.27 · 4 tuners" */
  std::string label() const;
  /** Compact form for lists: "FLEX 4K · 192.168.1.27". */
  std::string short_label() const;
};

/** The broadcast request: "any tuner, any device id". */
std::vector<std::uint8_t> encode_discover_request();

/**
 * Parses one reply datagram from `src_ip`. Returns nullopt for anything that
 * is not a well-formed discover reply from a tuner. The base URL from the
 * reply is only used if it points at `src_ip`; otherwise http://<src_ip>.
 */
std::optional<HdhrDevice> parse_discover_reply(const std::vector<std::uint8_t>& packet,
                                               const std::string& src_ip);

/**
 * Broadcasts a request on every IPv4 interface and collects replies for
 * `timeout` seconds. Blocking. Results are deduplicated and sorted by IP.
 * Throws HdhrError if no request could be sent at all.
 */
std::vector<HdhrDevice> discover_devices(double timeout = kHdhrDiscoverTimeout);

/** As above, sending to the given IPv4 addresses and port (tests). */
std::vector<HdhrDevice> discover_devices(const std::vector<std::string>& targets,
                                         std::uint16_t port, double timeout);

/**
 * Best effort: fetches each device's discover.json (in parallel) to fill
 * friendly_name and model_number. Failures leave the fields empty.
 */
void enrich_devices(std::vector<HdhrDevice>& devices, double timeout = 2.0,
                    const JsonGetter& getter = {});

namespace detail {
/** CRC-32 (IEEE 802.3) as used by the HDHomeRun packet trailer. */
std::uint32_t crc32(const std::uint8_t* data, std::size_t size);
/** header + payload + little-endian CRC. */
std::vector<std::uint8_t> encode_packet(std::uint16_t type,
                                        const std::vector<std::uint8_t>& payload);
}  // namespace detail

}  // namespace tv
