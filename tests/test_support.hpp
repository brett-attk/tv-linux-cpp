#pragma once

// Shared helpers for the unit tests: log capture, a GLib main-loop pump, a
// scratch directory and a tiny local HTTP server for the libcurl client.

#include "infra/log.hpp"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <glibmm/init.h>
#include <glibmm/main.h>
#include <spdlog/sinks/base_sink.h>

namespace test {

/** Thread-safe in-memory sink (background tasks log while tests read). */
class StringSink final : public spdlog::sinks::base_sink<std::mutex> {
 public:
  std::string text() {
    std::lock_guard<std::mutex> lock(mutex_);
    return text_;
  }

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    spdlog::memory_buf_t formatted;
    formatter_->format(msg, formatted);
    text_.append(formatted.data(), formatted.size());
  }
  void flush_() override {}

 private:
  std::string text_;
};

/** Sends every log line (all levels) to memory for the test's duration. */
class LogCapture {
 public:
  LogCapture() {
    tv::log::Config config;
    config.file_enabled = false;
    config.console = false;
    config.levels.global = tv::log::Level::trace;
    config.extra_sink = sink_;
    tv::log::init(config);
  }
  ~LogCapture() { tv::log::shutdown(); }

  std::string text() {
    tv::log::flush();
    return sink_->text();
  }
  bool contains(const std::string& needle) { return text().find(needle) != std::string::npos; }

 private:
  std::shared_ptr<StringSink> sink_ = std::make_shared<StringSink>();
};

/** Runs the default GLib main context until `done()` or exactly `timeout`. */
inline bool pump_until_exact(const std::function<bool()>& done, std::chrono::milliseconds timeout) {
  Glib::init();
  auto ctx = Glib::MainContext::get_default();
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!done()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    while (ctx->iteration(false)) {
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

/**
 * An upper bound on how long to wait for something, stretched by
 * TV_CPP_TEST_TIME_SCALE (sanitizer builds run threads several times slower).
 * Only for limits that a passing test never reaches.
 */
inline std::chrono::milliseconds scaled(std::chrono::milliseconds limit) {
  static const double scale = [] {
    const char* value = std::getenv("TV_CPP_TEST_TIME_SCALE");
    const double parsed = value ? std::atof(value) : 1.0;
    return parsed >= 1.0 ? parsed : 1.0;
  }();
  return std::chrono::milliseconds(static_cast<long long>(static_cast<double>(limit.count()) * scale));
}

/** Pumps the default GLib main context until `done()` or (scaled) `timeout`. */
inline bool pump_until(const std::function<bool()>& done,
                       std::chrono::milliseconds timeout = std::chrono::seconds(3)) {
  return pump_until_exact(done, scaled(timeout));
}

/** Runs the main context for a fixed time (never scaled). */
inline void pump_for(std::chrono::milliseconds duration) {
  pump_until_exact([] { return false; }, duration);
}

/** A fresh directory under the system temp dir, removed afterwards. */
class TempDir {
 public:
  explicit TempDir(const std::string& name)
      : path_(std::filesystem::temp_directory_path() /
              (name + "-" + std::to_string(::getpid()))) {
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

/**
 * Minimal HTTP/1.1 server on 127.0.0.1 for exercising the real libcurl code.
 * `handler(path)` returns the full response for each request (status line,
 * headers and body); `delay` stalls before answering (timeouts).
 */
class LocalHttpServer {
 public:
  using Handler = std::function<std::string(const std::string& path)>;

  explicit LocalHttpServer(Handler handler,
                           std::chrono::milliseconds delay = std::chrono::milliseconds(0))
      : handler_(std::move(handler)), delay_(delay) {
    fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int on = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    socklen_t len = sizeof(addr);
    ::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    ::listen(fd_, 8);
    thread_ = std::thread([this] { serve(); });
  }
  ~LocalHttpServer() {
    stop_ = true;
    thread_.join();
    ::close(fd_);
  }

  std::string base() const { return "http://127.0.0.1:" + std::to_string(port_); }
  int requests() const { return requests_.load(); }
  std::vector<std::string> paths() {
    std::lock_guard<std::mutex> lock(mutex_);
    return paths_;
  }
  /** Raw request heads (request line and headers), in arrival order. */
  std::vector<std::string> heads() {
    std::lock_guard<std::mutex> lock(mutex_);
    return heads_;
  }

  static std::string json(const std::string& body, int status = 200) {
    return "HTTP/1.1 " + std::to_string(status) +
           " X\r\nContent-Type: application/json\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
  }

 private:
  void serve() {
    while (!stop_) {
      pollfd pfd{fd_, POLLIN, 0};
      if (::poll(&pfd, 1, 20) <= 0) {
        continue;
      }
      const int client = ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
      if (client < 0) {
        continue;
      }
      std::string request;
      char buf[2048];
      while (request.find("\r\n\r\n") == std::string::npos) {
        pollfd cp{client, POLLIN, 0};
        if (::poll(&cp, 1, 1000) <= 0) {
          break;
        }
        const ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) {
          break;
        }
        request.append(buf, static_cast<std::size_t>(n));
      }
      const auto sp1 = request.find(' ');
      const auto sp2 = request.find(' ', sp1 + 1);
      const std::string path = sp1 == std::string::npos || sp2 == std::string::npos
                                   ? std::string()
                                   : request.substr(sp1 + 1, sp2 - sp1 - 1);
      {
        std::lock_guard<std::mutex> lock(mutex_);
        paths_.push_back(path);
        heads_.push_back(request.substr(0, request.find("\r\n\r\n")));
      }
      ++requests_;
      const auto until = std::chrono::steady_clock::now() + delay_;
      while (!stop_ && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      const std::string response = handler_(path);
      std::size_t sent = 0;
      while (sent < response.size()) {
        const ssize_t n = ::send(client, response.data() + sent, response.size() - sent,
                                 MSG_NOSIGNAL);
        if (n <= 0) {
          break;
        }
        sent += static_cast<std::size_t>(n);
      }
      ::close(client);
    }
  }

  Handler handler_;
  std::chrono::milliseconds delay_;
  int fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> requests_{0};
  std::mutex mutex_;
  std::vector<std::string> paths_;
  std::vector<std::string> heads_;
  std::thread thread_;
};

}  // namespace test
