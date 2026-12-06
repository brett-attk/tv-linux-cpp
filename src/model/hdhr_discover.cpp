#include "model/hdhr_discover.hpp"

#include "infra/log.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <set>
#include <string_view>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace tv {
namespace {

constexpr std::uint16_t kTypeDiscoverReq = 0x0002;
constexpr std::uint16_t kTypeDiscoverRpy = 0x0003;

constexpr std::uint8_t kTagDeviceType = 0x01;
constexpr std::uint8_t kTagDeviceId = 0x02;
constexpr std::uint8_t kTagTunerCount = 0x10;
constexpr std::uint8_t kTagBaseUrl = 0x2A;
constexpr std::uint8_t kTagMultiType = 0x2D;

constexpr std::uint32_t kDeviceTypeTuner = 0x00000001;
constexpr std::uint32_t kDeviceIdWildcard = 0xFFFFFFFF;

constexpr std::size_t kHeaderSize = 4;
constexpr std::size_t kCrcSize = 4;
constexpr std::size_t kMaxPacket = 3074;

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v >> 8));
  out.push_back(static_cast<std::uint8_t>(v));
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.push_back(static_cast<std::uint8_t>(v >> shift));
  }
}

std::uint32_t get_u32(const std::uint8_t* p) {
  return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) |
         (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

void put_tlv_u32(std::vector<std::uint8_t>& out, std::uint8_t tag, std::uint32_t v) {
  out.push_back(tag);
  out.push_back(4);
  put_u32(out, v);
}

/** RAII file descriptor. */
struct Fd {
  int fd = -1;
  explicit Fd(int f) : fd(f) {}
  ~Fd() {
    if (fd >= 0) {
      ::close(fd);
    }
  }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
};

/** 255.255.255.255 plus the broadcast address of each up, non-loopback NIC. */
std::vector<std::string> broadcast_targets() {
  std::set<std::string> targets{"255.255.255.255"};
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) {
    TV_LOG_DEBUG(log::kNet, "getifaddrs failed: {}", std::strerror(errno));
    return {targets.begin(), targets.end()};
  }
  for (const ifaddrs* ifa = list; ifa; ifa = ifa->ifa_next) {
    if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) {
      continue;
    }
    if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK) ||
        !(ifa->ifa_flags & IFF_BROADCAST) || !ifa->ifa_broadaddr) {
      continue;
    }
    char buf[INET_ADDRSTRLEN] = {};
    const auto* sin = reinterpret_cast<const sockaddr_in*>(ifa->ifa_broadaddr);
    if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
      targets.insert(buf);
    }
  }
  freeifaddrs(list);
  return {targets.begin(), targets.end()};
}

/** Sends the request to every target; returns how many sends succeeded. */
int send_requests(int fd, const std::vector<std::string>& targets, std::uint16_t port,
                  const std::vector<std::uint8_t>& request, std::string& last_error) {
  int sent = 0;
  for (const auto& target : targets) {
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, target.c_str(), &addr.sin_addr) != 1) {
      last_error = "invalid address " + target;
      continue;
    }
    if (sendto(fd, request.data(), request.size(), 0,
               reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
      last_error = std::strerror(errno);
      TV_LOG_DEBUG(log::kNet, "discovery send to {} failed: {}", target, last_error);
      continue;
    }
    ++sent;
  }
  return sent;
}

}  // namespace

namespace detail {

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
  std::uint32_t crc = 0xFFFFFFFF;
  for (std::size_t i = 0; i < size; ++i) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
  }
  return ~crc;
}

std::vector<std::uint8_t> encode_packet(std::uint16_t type,
                                        const std::vector<std::uint8_t>& payload) {
  std::vector<std::uint8_t> out;
  out.reserve(kHeaderSize + payload.size() + kCrcSize);
  put_u16(out, type);
  put_u16(out, static_cast<std::uint16_t>(payload.size()));
  out.insert(out.end(), payload.begin(), payload.end());
  const std::uint32_t crc = crc32(out.data(), out.size());
  for (int shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<std::uint8_t>(crc >> shift));
  }
  return out;
}

}  // namespace detail

std::string HdhrDevice::label() const {
  std::string name = friendly_name.empty() ? "HDHomeRun" : friendly_name;
  if (!model_number.empty() && name.find(model_number) == std::string::npos) {
    name += " (" + model_number + ")";
  }
  std::string out = name + " · " + device_id + " · " + ip;
  if (tuner_count > 0) {
    out += " · " + std::to_string(tuner_count) +
           (tuner_count == 1 ? " tuner" : " tuners");
  }
  return out;
}

std::string HdhrDevice::short_label() const {
  constexpr std::string_view kBrand = "HDHomeRun ";
  std::string name = friendly_name;
  if (name.size() > kBrand.size() && name.compare(0, kBrand.size(), kBrand) == 0) {
    name.erase(0, kBrand.size());
  }
  if (name.empty()) {
    name = model_number.empty() ? device_id : model_number;
  }
  return name + " · " + ip;
}

std::vector<std::uint8_t> encode_discover_request() {
  std::vector<std::uint8_t> payload;
  put_tlv_u32(payload, kTagDeviceType, kDeviceTypeTuner);
  put_tlv_u32(payload, kTagDeviceId, kDeviceIdWildcard);
  return detail::encode_packet(kTypeDiscoverReq, payload);
}

std::optional<HdhrDevice> parse_discover_reply(const std::vector<std::uint8_t>& packet,
                                               const std::string& src_ip) {
  if (packet.size() < kHeaderSize + kCrcSize) {
    return std::nullopt;
  }
  const std::size_t body_end = packet.size() - kCrcSize;
  const std::uint32_t want = std::uint32_t{packet[body_end]} |
                             (std::uint32_t{packet[body_end + 1]} << 8) |
                             (std::uint32_t{packet[body_end + 2]} << 16) |
                             (std::uint32_t{packet[body_end + 3]} << 24);
  if (detail::crc32(packet.data(), body_end) != want) {
    return std::nullopt;
  }
  const std::uint16_t type = static_cast<std::uint16_t>((packet[0] << 8) | packet[1]);
  const std::size_t length = static_cast<std::size_t>((packet[2] << 8) | packet[3]);
  if (type != kTypeDiscoverRpy || kHeaderSize + length != body_end) {
    return std::nullopt;
  }

  HdhrDevice device;
  device.ip = src_ip;
  bool is_tuner = false;
  bool has_id = false;
  std::string base_url;

  std::size_t pos = kHeaderSize;
  while (pos < body_end) {
    const std::uint8_t tag = packet[pos++];
    if (pos >= body_end) {
      return std::nullopt;
    }
    std::size_t len = packet[pos++];
    if (len & 0x80) {
      if (pos >= body_end) {
        return std::nullopt;
      }
      len = (len & 0x7F) | (std::size_t{packet[pos++]} << 7);
    }
    if (len > body_end - pos) {
      return std::nullopt;
    }
    const std::uint8_t* value = packet.data() + pos;
    switch (tag) {
      case kTagDeviceType:
        if (len == 4 && get_u32(value) == kDeviceTypeTuner) {
          is_tuner = true;
        }
        break;
      case kTagMultiType:
        for (std::size_t i = 0; i + 4 <= len; i += 4) {
          if (get_u32(value + i) == kDeviceTypeTuner) {
            is_tuner = true;
          }
        }
        break;
      case kTagDeviceId:
        if (len == 4) {
          char buf[9];
          std::snprintf(buf, sizeof(buf), "%08X", get_u32(value));
          device.device_id = buf;
          has_id = true;
        }
        break;
      case kTagTunerCount:
        if (len == 1) {
          device.tuner_count = value[0];
        }
        break;
      case kTagBaseUrl:
        base_url.assign(reinterpret_cast<const char*>(value), len);
        break;
      default:
        break;  // includes the device auth string, which is never kept
    }
    pos += len;
  }
  if (!is_tuner || !has_id) {
    return std::nullopt;
  }

  device.base_url = "http://" + src_ip;
  if (!base_url.empty()) {
    try {
      device.base_url = validate_fetch_url(base_url, src_ip);
    } catch (const HdhrError& exc) {
      TV_LOG_WARN(log::kHdhr, "Ignoring base URL {} from {}: {}", base_url, src_ip,
                  exc.what());
    }
  }
  while (!device.base_url.empty() && device.base_url.back() == '/') {
    device.base_url.pop_back();
  }
  return device;
}

std::vector<HdhrDevice> discover_devices(double timeout) {
  return discover_devices(broadcast_targets(), kHdhrDiscoverPort, timeout);
}

namespace detail {

std::vector<std::string> broadcast_targets() { return tv::broadcast_targets(); }

void udp_broadcast(const std::vector<std::string>& targets, std::uint16_t port,
                   const std::vector<std::uint8_t>& request, double timeout,
                   const std::string& what, const UdpReplyHandler& on_reply) {
  using Clock = std::chrono::steady_clock;
  const Fd sock(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
  if (sock.fd < 0) {
    throw HdhrError(std::string("Could not open a network socket for discovery: ") +
                        std::strerror(errno),
                    true);
  }
  const int on = 1;
  setsockopt(sock.fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));

  const auto started = Clock::now();
  const auto deadline =
      started + std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<double>(std::max(timeout, 0.1)));
  const auto resend_every = (deadline - started) / 3;

  if (log::enabled(log::kNet, log::Level::debug)) {
    std::string list;
    for (const auto& target : targets) {
      list += (list.empty() ? "" : ", ") + target;
    }
    TV_LOG_DEBUG(log::kNet, "Discovering {} via {} (port {})", what, list, port);
  }

  std::string last_error = "no targets";
  if (send_requests(sock.fd, targets, port, request, last_error) == 0) {
    throw HdhrError("Could not send the " + what + " discovery broadcast: " + last_error,
                    true);
  }
  auto next_send = started + resend_every;
  int sends_left = 2;

  std::vector<std::uint8_t> buf(kMaxPacket);
  while (true) {
    const auto now = Clock::now();
    if (now >= deadline) {
      break;
    }
    if (sends_left > 0 && now >= next_send) {
      send_requests(sock.fd, targets, port, request, last_error);
      --sends_left;
      next_send += resend_every;
    }
    const auto until = sends_left > 0 ? std::min(next_send, deadline) : deadline;
    const auto wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             until - Clock::now())
                             .count();
    pollfd pfd{sock.fd, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, static_cast<int>(std::max<long long>(wait_ms, 0)));
    if (ready < 0 && errno != EINTR) {
      TV_LOG_WARN(log::kNet, "discovery poll failed: {}", std::strerror(errno));
      break;
    }
    if (ready <= 0) {
      continue;
    }
    sockaddr_in from{};
    socklen_t from_len = sizeof(from);
    const ssize_t n = ::recvfrom(sock.fd, buf.data(), buf.size(), 0,
                                 reinterpret_cast<sockaddr*>(&from), &from_len);
    if (n <= 0 || from.sin_family != AF_INET) {
      continue;
    }
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
    on_reply(std::vector<std::uint8_t>(buf.begin(), buf.begin() + n), ip);
  }
}

}  // namespace detail

std::vector<HdhrDevice> discover_devices(const std::vector<std::string>& targets,
                                         std::uint16_t port, double timeout) {
  std::vector<HdhrDevice> found;
  std::set<std::string> seen;
  detail::udp_broadcast(
      targets, port, encode_discover_request(), timeout, "HDHomeRun",
      [&](const std::vector<std::uint8_t>& packet, const std::string& ip) {
        auto device = parse_discover_reply(packet, ip);
        if (!device) {
          TV_LOG_TRACE(log::kNet, "ignored {}-byte datagram from {}", packet.size(), ip);
          return;
        }
        if (seen.insert(device->device_id).second) {
          TV_LOG_DEBUG(log::kHdhr, "Discovered HDHomeRun {} at {} ({} tuner(s))",
                       device->device_id, device->base_url, device->tuner_count);
          found.push_back(std::move(*device));
        }
      });

  std::sort(found.begin(), found.end(), [](const HdhrDevice& a, const HdhrDevice& b) {
    in_addr x{}, y{};
    inet_pton(AF_INET, a.ip.c_str(), &x);
    inet_pton(AF_INET, b.ip.c_str(), &y);
    return ntohl(x.s_addr) < ntohl(y.s_addr);
  });
  TV_LOG_INFO(log::kHdhr, "Found {} HDHomeRun device(s) on the local network",
              found.size());
  return found;
}

void enrich_devices(std::vector<HdhrDevice>& devices, double timeout,
                    const JsonGetter& getter_arg) {
  const JsonGetter getter =
      getter_arg ? getter_arg
                 : JsonGetter([](const std::string& url, double t) {
                     return http_get_json(url, t);
                   });
  std::vector<std::future<nlohmann::json>> pending;
  pending.reserve(devices.size());
  for (const auto& device : devices) {
    pending.push_back(std::async(std::launch::async, getter,
                                 device.base_url + "/discover.json", timeout));
  }
  for (std::size_t i = 0; i < devices.size(); ++i) {
    try {
      const nlohmann::json data = pending[i].get();
      if (!data.is_object()) {
        continue;
      }
      if (data.contains("FriendlyName") && data["FriendlyName"].is_string()) {
        devices[i].friendly_name = data["FriendlyName"].get<std::string>();
      }
      if (data.contains("ModelNumber") && data["ModelNumber"].is_string()) {
        devices[i].model_number = data["ModelNumber"].get<std::string>();
      }
    } catch (const std::exception& exc) {
      TV_LOG_DEBUG(log::kHdhr, "No discover.json details for {}: {}",
                   devices[i].ip, exc.what());
    }
  }
}

}  // namespace tv
