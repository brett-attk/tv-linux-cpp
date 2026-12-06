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
                       std::chrono::milliseconds beat)
    : threshold_(threshold), beat_(beat), last_beat_ms_(now_ms()) {
  heartbeat_ = Glib::signal_timeout().connect(
      [this] {
        last_beat_ms_.store(now_ms());
        return true;
      },
      static_cast<unsigned int>(beat_.count()));
  thread_ = std::thread([this] {
    log::set_thread_name("ui-watchdog");
    watch();
  });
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
