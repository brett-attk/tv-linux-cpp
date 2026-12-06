#include "infra/background.hpp"

#include "infra/log.hpp"

#include <condition_variable>
#include <mutex>
#include <thread>

#include <glibmm/main.h>

namespace tv::bg {
namespace {

struct Tracker {
  std::mutex mutex;
  std::condition_variable idle;
  int running = 0;
};

// Leaked on purpose: detached workers may still use it during exit.
Tracker& tracker() {
  static Tracker* instance = new Tracker;
  return *instance;
}

void finished() {
  Tracker& t = tracker();
  {
    std::lock_guard<std::mutex> lock(t.mutex);
    --t.running;
  }
  t.idle.notify_all();
}

}  // namespace

void run(const std::string& name, std::function<void()> work) {
  Tracker& t = tracker();
  {
    std::lock_guard<std::mutex> lock(t.mutex);
    ++t.running;
  }
  try {
    std::thread([name, work = std::move(work)] {
      log::set_thread_name(name.c_str());
      const auto started = std::chrono::steady_clock::now();
      try {
        work();
      } catch (const std::exception& exc) {
        TV_LOG_ERROR(log::kApp, "Background task '{}' failed: {}", name,
                     log::describe(exc));
      } catch (...) {
        TV_LOG_ERROR(log::kApp, "Background task '{}' failed with an unknown error",
                     name);
      }
      TV_LOG_DEBUG(log::kApp, "Background task '{}' finished in {} ms", name,
                   std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - started)
                       .count());
      finished();
    }).detach();
  } catch (const std::exception& exc) {
    // Thread creation failed (resource exhaustion): never take the UI down.
    finished();
    TV_LOG_ERROR(log::kApp, "Could not start background task '{}': {}", name,
                 log::describe(exc));
  }
}

void post(const LifetimePtr& life, std::function<void()> fn) {
  // g_idle_add is thread-safe; the callback runs on the default main loop.
  Glib::signal_idle().connect_once([life, fn = std::move(fn)] {
    if (!life || !life->alive()) {
      return;
    }
    try {
      fn();
    } catch (const std::exception& exc) {
      TV_LOG_ERROR(log::kApp, "UI callback from a background task failed: {}",
                   log::describe(exc));
    } catch (...) {
      TV_LOG_ERROR(log::kApp, "UI callback from a background task failed");
    }
  });
}

int in_flight() {
  Tracker& t = tracker();
  std::lock_guard<std::mutex> lock(t.mutex);
  return t.running;
}

bool wait_for_idle(std::chrono::milliseconds timeout) {
  Tracker& t = tracker();
  std::unique_lock<std::mutex> lock(t.mutex);
  return t.idle.wait_for(lock, timeout, [&] { return t.running == 0; });
}

namespace {
std::atomic<bool> g_unclean{false};
}  // namespace

void note_unclean_shutdown(const char* why) {
  if (!g_unclean.exchange(true)) {
    TV_LOG_WARN(log::kApp, "Unclean shutdown: {}", why);
  }
}

bool unclean_shutdown() { return g_unclean.load(); }

}  // namespace tv::bg
