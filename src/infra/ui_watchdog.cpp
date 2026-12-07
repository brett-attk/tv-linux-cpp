#include "infra/ui_watchdog.hpp"

#include "infra/log.hpp"

#include <glibmm/main.h>

namespace tv {

long long UiWatchdog::now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

UiWatchdog::UiWatchdog(std::chrono::milliseconds threshold,
                       std::chrono::milliseconds beat,
                       std::chrono::milliseconds budget)
    : threshold_(threshold), beat_(beat), budget_(budget), last_beat_ms_(now_ms()) {
  heartbeat_ = Glib::signal_timeout().connect(
      [this] {
        const long long now = now_ms();
        const long long late = now - last_beat_ms_.exchange(now) - beat_.count();
        if (late > 0) {
          long long seen = max_late_ms_.load();
          while (late > seen && !max_late_ms_.compare_exchange_weak(seen, late)) {
          }
          if (late > budget_.count()) {
            ++late_beats_;
            TV_LOG_DEBUG(log::kUi, "UI thread hitch: heartbeat ran {} ms late", late);
          }
        }
        return true;
      },
      static_cast<unsigned int>(beat_.count()));
  thread_ = std::thread([this] {
    log::set_thread_name("ui-watchdog");
    watch();
  });
}

void UiWatchdog::reset_lateness() {
  // Called on the UI thread, which is therefore responsive now: measure the
  // next heartbeat from here, not from whatever ran before the reset.
  last_beat_ms_ = now_ms();
  max_late_ms_ = 0;
  late_beats_ = 0;
}

UiWatchdog::~UiWatchdog() {
  heartbeat_.disconnect();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
  }
  wake_.notify_all();
  if (thread_.joinable()) {
    thread_.join();  // wakes within one beat
  }
}

void UiWatchdog::watch() {
  bool stalled = false;
  long long stalled_since = 0;  // last heartbeat before the stall
  std::unique_lock<std::mutex> lock(mutex_);
  while (!stop_) {
    wake_.wait_for(lock, beat_, [this] { return stop_; });
    if (stop_) {
      break;
    }
    const long long beat = last_beat_ms_.load();
    const long long silent = now_ms() - beat;
    if (!stalled && silent > threshold_.count()) {
      stalled = true;
      stalled_since = beat;
      ++stalls_;
      TV_LOG_WARN(log::kUi, "UI thread unresponsive for {} ms", silent);
    } else if (stalled && beat != stalled_since) {
      stalled = false;
      TV_LOG_INFO(log::kUi, "UI thread responsive again after {} ms",
                  beat - stalled_since);
    }
  }
}

}  // namespace tv
