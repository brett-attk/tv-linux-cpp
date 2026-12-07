#pragma once

// Background work for the GTK app. Everything that can block (network, disk,
// device I/O) runs through here so the main (UI) thread never waits on it.
//
//   auto life = bg::Lifetime::create();         // owned by the UI object
//   bg::run("guide-fetch", [life, ...] {        // on a worker thread
//     auto data = fetch(...);                   // may block; may throw
//     bg::post(life, [this, data] { show(data); });  // back on the UI thread
//   });
//   life->end();                                // in the UI object's destructor
//
// Workers never touch the UI object directly; post() drops the callback once
// the object's Lifetime has ended, so a slow worker can outlive the window
// without blocking its destruction. Exceptions escaping a worker are logged,
// never propagated (an uncaught exception in a thread aborts the process).

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace tv::bg {

/** Shared "is the owner still alive" flag; ended on the UI thread. */
class Lifetime {
 public:
  static std::shared_ptr<Lifetime> create() { return std::make_shared<Lifetime>(); }
  bool alive() const { return alive_.load(); }
  void end() { alive_.store(false); }

 private:
  std::atomic<bool> alive_{true};
};

using LifetimePtr = std::shared_ptr<Lifetime>;

/**
 * Runs `work` on a new detached thread named `name` (max 15 chars shown).
 * Logs failures and, at DEBUG, how long the task took.
 */
void run(const std::string& name, std::function<void()> work);

/**
 * Queues `fn` on the default GLib main loop (the UI thread). It is skipped if
 * `life` has ended by the time it runs. Safe to call from any thread.
 */
void post(const LifetimePtr& life, std::function<void()> fn);

/**
 * Runs `fn` on the UI thread after `delay` (zero: as soon as the loop is idle),
 * unless `life` has ended by then, so a deferred UI update can never reach an
 * object that is gone. Call on the UI thread. Exceptions from `fn` are logged.
 */
void after(const LifetimePtr& life, std::chrono::milliseconds delay, std::function<void()> fn);

/** Number of run() tasks still executing. */
int in_flight();

/**
 * Waits up to `timeout` for running tasks to finish (used at exit so no
 * worker is still logging or using libcurl while the process tears down).
 * Returns false if some are still running.
 */
bool wait_for_idle(std::chrono::milliseconds timeout);

/**
 * Records that something could not be shut down cleanly (e.g. libmpv hung).
 * main() then exits without static destructors, which a still-running thread
 * could otherwise race with.
 */
void note_unclean_shutdown(const char* why);
bool unclean_shutdown();

}  // namespace tv::bg
