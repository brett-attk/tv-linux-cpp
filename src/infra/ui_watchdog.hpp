#pragma once

// Detects a blocked UI thread. A GLib timeout on the main loop records a
// heartbeat; a separate thread logs a WARN when the heartbeat stalls past the
// threshold, and an INFO with the total once the UI thread responds again.
// Each heartbeat also measures how late it ran, so short hitches (too short
// to warn about, long enough to drop video frames) are counted too; the perf
// harness turns those into a pass/fail budget. Purely diagnostic: it never
// interferes with the main loop.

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
                      std::chrono::milliseconds beat = std::chrono::milliseconds(100),
                      std::chrono::milliseconds budget = std::chrono::milliseconds(50));
  ~UiWatchdog();

  UiWatchdog(const UiWatchdog&) = delete;
  UiWatchdog& operator=(const UiWatchdog&) = delete;

  /** Number of stalls reported so far (tests, diagnostics). */
  int stalls() const { return stalls_.load(); }

  /** Longest delay of a heartbeat past its due time since the last reset. */
  long long max_late_ms() const { return max_late_ms_.load(); }
  /** Heartbeats since the last reset that ran more than `budget` late. */
  int late_beats() const { return late_beats_.load(); }
  /** The lateness that counts toward late_beats(). */
  std::chrono::milliseconds budget() const { return budget_; }
  /** Starts the lateness statistics over (UI thread; e.g. once playback starts). */
  void reset_lateness();

 private:
  void watch();
  static long long now_ms();

  const std::chrono::milliseconds threshold_;
  const std::chrono::milliseconds beat_;
  const std::chrono::milliseconds budget_;
  std::atomic<long long> last_beat_ms_;
  std::atomic<int> stalls_{0};
  std::atomic<long long> max_late_ms_{0};
  std::atomic<int> late_beats_{0};
  sigc::connection heartbeat_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace tv
