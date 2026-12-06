#include "model/hdhr_discover.hpp"

#include <atomic>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

using tv::HdhrDevice;
using Bytes = std::vector<std::uint8_t>;

namespace {

void tlv(Bytes& out, std::uint8_t tag, const Bytes& value) {
  out.push_back(tag);
  if (value.size() < 128) {
    out.push_back(static_cast<std::uint8_t>(value.size()));
  } else {
    out.push_back(static_cast<std::uint8_t>((value.size() & 0x7F) | 0x80));
    out.push_back(static_cast<std::uint8_t>(value.size() >> 7));
  }
  out.insert(out.end(), value.begin(), value.end());
}

Bytes u32(std::uint32_t v) {
  return {static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(v >> 16),
          static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)};
}

Bytes str(const std::string& s) { return Bytes(s.begin(), s.end()); }

struct Reply {
  std::uint32_t type = 1;
  std::uint32_t id = 0x1050A1B2;
  int tuners = 2;
  std::string base_url;
  std::string padding;  // forces a 2-byte TLV length when long
  std::uint16_t packet_type = 0x0003;

  Bytes encode() const {
    Bytes payload;
    tlv(payload, 0x01, u32(type));
    tlv(payload, 0x02, u32(id));
    tlv(payload, 0x10, {static_cast<std::uint8_t>(tuners)});
    tlv(payload, 0x2B, str("device-auth-secret"));
    if (!padding.empty()) {
      tlv(payload, 0x7F, str(padding));
    }
    if (!base_url.empty()) {
      tlv(payload, 0x2A, str(base_url));
    }
    return tv::detail::encode_packet(packet_type, payload);
  }
};

}  // namespace

TEST_CASE("crc32 matches the IEEE check value", "[discover]") {
  const std::string text = "123456789";
  REQUIRE(tv::detail::crc32(reinterpret_cast<const std::uint8_t*>(text.data()),
                            text.size()) == 0xCBF43926u);
}

TEST_CASE("discover request asks for any tuner", "[discover]") {
  const Bytes req = tv::encode_discover_request();
  const Bytes body = {0x00, 0x02, 0x00, 0x0C,                    // type, length
                      0x01, 0x04, 0x00, 0x00, 0x00, 0x01,        // device type: tuner
                      0x02, 0x04, 0xFF, 0xFF, 0xFF, 0xFF};       // device id: any
  REQUIRE(req.size() == body.size() + 4);
  REQUIRE(Bytes(req.begin(), req.begin() + body.size()) == body);
  const std::uint32_t crc = tv::detail::crc32(body.data(), body.size());
  REQUIRE(req[16] == (crc & 0xFF));
  REQUIRE(req[19] == (crc >> 24));
}

TEST_CASE("parse_discover_reply reads a tuner reply", "[discover]") {
  Reply r;
  r.base_url = "http://192.168.1.27:80/";
  const auto device = tv::parse_discover_reply(r.encode(), "192.168.1.27");
  REQUIRE(device);
  REQUIRE(device->device_id == "1050A1B2");
  REQUIRE(device->ip == "192.168.1.27");
  REQUIRE(device->tuner_count == 2);
  REQUIRE(device->base_url == "http://192.168.1.27:80");
  REQUIRE(device->label() == "HDHomeRun · 1050A1B2 · 192.168.1.27 · 2 tuners");
}

TEST_CASE("parse_discover_reply falls back to the sender address", "[discover]") {
  Reply missing;
  REQUIRE(tv::parse_discover_reply(missing.encode(), "10.0.0.9")->base_url ==
          "http://10.0.0.9");

  Reply elsewhere;
  elsewhere.base_url = "http://evil.example";
  REQUIRE(tv::parse_discover_reply(elsewhere.encode(), "10.0.0.9")->base_url ==
          "http://10.0.0.9");

  Reply bad_scheme;
  bad_scheme.base_url = "file:///etc/passwd";
  REQUIRE(tv::parse_discover_reply(bad_scheme.encode(), "10.0.0.9")->base_url ==
          "http://10.0.0.9");
}

TEST_CASE("parse_discover_reply handles two-byte TLV lengths", "[discover]") {
  Reply r;
  r.padding = std::string(300, 'x');
  r.base_url = "http://10.0.0.9";
  const auto device = tv::parse_discover_reply(r.encode(), "10.0.0.9");
  REQUIRE(device);
  REQUIRE(device->base_url == "http://10.0.0.9");
}

TEST_CASE("parse_discover_reply rejects malformed packets", "[discover]") {
  Reply good;
  Bytes bad_crc = good.encode();
  bad_crc.back() ^= 0x01;
  REQUIRE_FALSE(tv::parse_discover_reply(bad_crc, "10.0.0.9"));

  Reply request_type;
  request_type.packet_type = 0x0002;
  REQUIRE_FALSE(tv::parse_discover_reply(request_type.encode(), "10.0.0.9"));

  Reply storage;
  storage.type = 5;
  REQUIRE_FALSE(tv::parse_discover_reply(storage.encode(), "10.0.0.9"));

  // TLV claims more bytes than the packet holds.
  const Bytes truncated =
      tv::detail::encode_packet(0x0003, {0x01, 0x04, 0x00, 0x00, 0x00, 0x01, 0x02, 0x09});
  REQUIRE_FALSE(tv::parse_discover_reply(truncated, "10.0.0.9"));

  REQUIRE_FALSE(tv::parse_discover_reply({0x00, 0x03}, "10.0.0.9"));
  REQUIRE_FALSE(tv::parse_discover_reply({}, "10.0.0.9"));
}

TEST_CASE("discover_devices collects and dedupes loopback replies", "[discover]") {
  const int server = ::socket(AF_INET, SOCK_DGRAM, 0);
  REQUIRE(server >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  REQUIRE(::bind(server, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  socklen_t len = sizeof(addr);
  REQUIRE(::getsockname(server, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
  const std::uint16_t port = ntohs(addr.sin_port);

  std::atomic<int> requests{0};
  std::atomic<bool> stop{false};
  std::thread responder([&] {
    std::uint8_t buf[512];
    while (!stop) {
      pollfd pfd{server, POLLIN, 0};
      if (::poll(&pfd, 1, 50) <= 0) {
        continue;
      }
      sockaddr_in from{};
      socklen_t from_len = sizeof(from);
      const ssize_t n = ::recvfrom(server, buf, sizeof(buf), 0,
                                   reinterpret_cast<sockaddr*>(&from), &from_len);
      if (n <= 0 || Bytes(buf, buf + n) != tv::encode_discover_request()) {
        continue;
      }
      ++requests;
      Reply r;  // the same device answers every (re)sent request
      r.base_url = "http://127.0.0.1:5004";
      const Bytes reply = r.encode();
      ::sendto(server, reply.data(), reply.size(), 0,
               reinterpret_cast<sockaddr*>(&from), from_len);
    }
  });

  const auto devices = tv::discover_devices({"127.0.0.1"}, port, 0.6);
  stop = true;
  responder.join();
  ::close(server);

  REQUIRE(requests >= 2);  // the request is re-sent
  REQUIRE(devices.size() == 1);
  REQUIRE(devices[0].device_id == "1050A1B2");
  REQUIRE(devices[0].base_url == "http://127.0.0.1:5004");
}

TEST_CASE("discover_devices fails when nothing can be sent", "[discover]") {
  REQUIRE_THROWS_AS(tv::discover_devices({"not-an-ip"}, 65001, 0.2), tv::HdhrError);
}

TEST_CASE("enrich_devices fills names and tolerates failures", "[discover]") {
  std::vector<HdhrDevice> devices(2);
  devices[0].device_id = "1050A1B2";
  devices[0].ip = "10.0.0.5";
  devices[0].base_url = "http://10.0.0.5";
  devices[0].tuner_count = 4;
  devices[1].device_id = "10AABBCC";
  devices[1].ip = "10.0.0.6";
  devices[1].base_url = "http://10.0.0.6";

  tv::enrich_devices(devices, 1.0, [](const std::string& url, double) {
    if (url == "http://10.0.0.5/discover.json") {
      return nlohmann::json{{"FriendlyName", "HDHomeRun FLEX 4K"},
                            {"ModelNumber", "HDFX-4K"},
                            {"DeviceAuth", "secret"}};
    }
    throw tv::HdhrError("unreachable", true);
  });
  REQUIRE(devices[0].label() ==
          "HDHomeRun FLEX 4K (HDFX-4K) · 1050A1B2 · 10.0.0.5 · 4 tuners");
  REQUIRE(devices[1].friendly_name.empty());
  REQUIRE(devices[1].label() == "HDHomeRun · 10AABBCC · 10.0.0.6");
  REQUIRE(devices[0].short_label() == "FLEX 4K · 10.0.0.5");
  REQUIRE(devices[1].short_label() == "10AABBCC · 10.0.0.6");
  devices[1].model_number = "HDHR5-2US";
  REQUIRE(devices[1].short_label() == "HDHR5-2US · 10.0.0.6");
}

TEST_CASE("parse_discover_reply accepts a multi-type tuner", "[discover]") {
  Bytes payload;
  Bytes types = u32(5);  // storage
  const Bytes tuner = u32(1);
  types.insert(types.end(), tuner.begin(), tuner.end());
  tlv(payload, 0x2D, types);
  tlv(payload, 0x02, u32(0x10A0B0C0));
  const auto device =
      tv::parse_discover_reply(tv::detail::encode_packet(0x0003, payload), "192.168.1.9");
  REQUIRE(device);
  REQUIRE(device->device_id == "10A0B0C0");

  Bytes storage_only;
  tlv(storage_only, 0x2D, u32(5));
  tlv(storage_only, 0x02, u32(0x10A0B0C0));
  REQUIRE_FALSE(
      tv::parse_discover_reply(tv::detail::encode_packet(0x0003, storage_only), "192.168.1.9"));
}
