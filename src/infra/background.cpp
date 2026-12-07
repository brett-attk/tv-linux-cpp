#include "infra/background.hpp"

#include "infra/log.hpp"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

#include <glib.h>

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

namespace {

// Results waiting for the UI thread. Workers append under the mutex and wake
// the main loop with one plain g_idle_add; the UI thread drains the whole
// queue in that idle callback. Nothing GLib- or sigc-specific is built off the
// UI thread, and the hand-over is a std::mutex the race detector can see.
struct PostQueue {
  std::mutex mutex;
  std::deque<std::pair<LifetimePtr, std::function<void()>>> items;
  bool scheduled = false;
};

// Leaked on purpose, like the tracker: workers may post during exit.
PostQueue& post_queue() {
  static PostQueue* instance = new PostQueue;
  return *instance;
}

void run_guarded(const LifetimePtr& life, const std::function<void()>& fn, const char* what) {
  if (!life || !life->alive()) {
    return;
  }
  try {
    fn();
  } catch (const std::exception& exc) {
    TV_LOG_ERROR(log::kApp, "{} failed: {}", what, log::describe(exc));
  } catch (...) {
    TV_LOG_ERROR(log::kApp, "{} failed with an unknown error", what);
  }
}

gboolean drain_posts(gpointer) {
  PostQueue& q = post_queue();
  std::deque<std::pair<LifetimePtr, std::function<void()>>> batch;
  {
    std::lock_guard<std::mutex> lock(q.mutex);
    batch.swap(q.items);
    q.scheduled = false;
  }
  for (auto& [life, fn] : batch) {
    run_guarded(life, fn, "UI callback from a background task");
  }
  return G_SOURCE_REMOVE;
}

struct Deferred {
  LifetimePtr life;
  std::function<void()> fn;
};

gboolean run_deferred(gpointer data) {
  const auto* d = static_cast<Deferred*>(data);
  run_guarded(d->life, d->fn, "Deferred UI callback");
  return G_SOURCE_REMOVE;
}

void free_deferred(gpointer data) { delete static_cast<Deferred*>(data); }

}  // namespace

void post(const LifetimePtr& life, std::function<void()> fn) {
  PostQueue& q = post_queue();
  bool schedule = false;
  {
    std::lock_guard<std::mutex> lock(q.mutex);
    q.items.emplace_back(life, std::move(fn));
    schedule = !q.scheduled;
    q.scheduled = true;
  }
  if (schedule) {
    g_idle_add(&drain_posts, nullptr);  // thread-safe; runs on the default main loop
  }
}

void after(const LifetimePtr& life, std::chrono::milliseconds delay, std::function<void()> fn) {
  auto* d = new Deferred{life, std::move(fn)};
  if (delay.count() <= 0) {
    g_idle_add_full(G_PRIORITY_DEFAULT_IDLE, &run_deferred, d, &free_deferred);
  } else {
    g_timeout_add_full(G_PRIORITY_DEFAULT, static_cast<guint>(delay.count()), &run_deferred, d,
                       &free_deferred);
  }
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
