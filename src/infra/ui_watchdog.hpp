#pragma once

// Detects a blocked UI thread. A GLib timeout on the main loop records a
// heartbeat; a separate thread logs a WARN when the heartbeat stalls past the
// threshold, and an INFO with the total once the UI thread responds again.
// Purely diagnostic: it never interferes with the main loop.

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#include <sigc++/connection.h>

namespace tv {

class UiWatchdog {
 public:
  explicit UiWatchdog(std::chrono::milliseconds threshold = std::chrono::milliseconds(750),
                      std::chrono::milliseconds beat = std::chrono::milliseconds(100));
  ~UiWatchdog();

  UiWatchdog(const UiWatchdog&) = delete;
  UiWatchdog& operator=(const UiWatchdog&) = delete;

  /** Number of stalls reported so far (tests, diagnostics). */
  int stalls() const { return stalls_.load(); }

 private:
  void watch();
  static long long now_ms();

  const std::chrono::milliseconds threshold_;
  const std::chrono::milliseconds beat_;
  std::atomic<long long> last_beat_ms_;
  std::atomic<int> stalls_{0};
  sigc::connection heartbeat_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace tv
