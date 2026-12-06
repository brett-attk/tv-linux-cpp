#include "model/lan_scan.hpp"

#include "infra/log.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>

#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace tv {

std::vector<std::string> subnet_hosts(const std::string& ip, int prefix) {
  in_addr addr{};
  if (inet_pton(AF_INET, ip.c_str(), &addr) != 1 || prefix < 0 || prefix > 32) {
    return {};
  }
  prefix = std::max(prefix, 24);  // never sweep more than our /24
  if (prefix >= 31) {
    return {ip};  // point-to-point: just us
  }
  const std::uint32_t self = ntohl(addr.s_addr);
  const std::uint32_t mask = prefix == 0 ? 0 : ~std::uint32_t{0} << (32 - prefix);
  const std::uint32_t network = self & mask;
  const std::uint32_t broadcast = network | ~mask;
  std::vector<std::string> out;
  for (std::uint32_t h = network + 1; h < broadcast; ++h) {
    in_addr a{};
    a.s_addr = htonl(h);
    char buf[INET_ADDRSTRLEN] = {};
    if (inet_ntop(AF_INET, &a, buf, sizeof(buf))) {
      out.emplace_back(buf);
    }
  }
  return out;
}

std::vector<std::string> lan_hosts() {
  std::set<std::string> hosts{"127.0.0.1"};
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) {
    TV_LOG_DEBUG(log::kNet, "getifaddrs failed: {}", std::strerror(errno));
    return {hosts.begin(), hosts.end()};
  }
  for (const ifaddrs* ifa = list; ifa; ifa = ifa->ifa_next) {
    if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET || !ifa->ifa_netmask ||
        !(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) {
      continue;
    }
    const auto* sin = reinterpret_cast<const sockaddr_in*>(ifa->ifa_addr);
    const auto* mask = reinterpret_cast<const sockaddr_in*>(ifa->ifa_netmask);
    char buf[INET_ADDRSTRLEN] = {};
    if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) {
      continue;
    }
    const int prefix = __builtin_popcount(ntohl(mask->sin_addr.s_addr));
    for (auto& h : subnet_hosts(buf, prefix)) {
      hosts.insert(std::move(h));
    }
  }
  freeifaddrs(list);
  return {hosts.begin(), hosts.end()};
}

std::vector<std::string> tcp_scan(const std::vector<std::string>& hosts, std::uint16_t port,
                                  double timeout) {
  struct Probe {
    std::size_t host;
    int fd;
  };
  std::vector<bool> open(hosts.size(), false);
  // In batches, to stay well under the open-file limit.
  constexpr std::size_t kBatch = 256;
  for (std::size_t first = 0; first < hosts.size(); first += kBatch) {
    std::vector<Probe> probes;
    for (std::size_t i = first; i < std::min(hosts.size(), first + kBatch); ++i) {
      sockaddr_in addr{};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(port);
      if (inet_pton(AF_INET, hosts[i].c_str(), &addr.sin_addr) != 1) {
        continue;
      }
      const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      if (fd < 0) {
        continue;
      }
      const int rc = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr));
      if (rc == 0) {
        open[i] = true;
        ::close(fd);
      } else if (errno == EINPROGRESS) {
        probes.push_back({i, fd});
      } else {
        ::close(fd);
      }
    }
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(static_cast<long long>(timeout * 1000));
    while (!probes.empty()) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
      if (left <= 0) {
        break;
      }
      std::vector<pollfd> fds;
      for (const auto& p : probes) {
        fds.push_back({p.fd, POLLOUT, 0});
      }
      if (::poll(fds.data(), fds.size(), static_cast<int>(left)) <= 0) {
        continue;  // timeout ends the loop above; EINTR retries
      }
      std::vector<Probe> pending;
      for (std::size_t k = 0; k < probes.size(); ++k) {
        if (fds[k].revents == 0) {
          pending.push_back(probes[k]);
          continue;
        }
        int err = 0;
        socklen_t len = sizeof(err);
        if (::getsockopt(probes[k].fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0) {
          open[probes[k].host] = true;
        }
        ::close(probes[k].fd);
      }
      probes.swap(pending);
    }
    for (const auto& p : probes) {
      ::close(p.fd);
    }
  }
  std::vector<std::string> out;
  for (std::size_t i = 0; i < hosts.size(); ++i) {
    if (open[i]) {
      out.push_back(hosts[i]);
    }
  }
  return out;
}

}  // namespace tv
