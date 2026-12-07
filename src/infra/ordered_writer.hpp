#pragma once

#include "infra/background.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace tv {

/**
 * Saves files off the UI thread, in order. Each file is a key: when several
 * writes for one key are queued, only the newest runs, so a slow older save
 * can never overwrite a newer one (or undo a delete). Writes of one writer run
 * one at a time. The UI thread only takes a ticket and starts a worker; the
 * caller hands over a snapshot, so memory stays the source of truth.
 *
 * A failed write is logged, and reported to `on_error` on the UI thread while
 * `life` is alive. The next write of that key saves the whole state again.
 * Pending writes finish during exit (main waits for background tasks).
 */
class OrderedWriter {
 public:
  /** UI thread: `what` names the file ("channels"), `message` the cause. */
  using ErrorHandler = std::function<void(const std::string& what, const std::string& message)>;

  explicit OrderedWriter(bg::LifetimePtr life = {}, ErrorHandler on_error = {});

  /**
   * Queues `work` (runs on a worker; may throw) as the newest write of `key`.
   * `what` is used in logs and error messages.
   */
  void write(const std::string& key, const std::string& what, std::function<void()> work);

  /** Number of writes queued or running (tests, diagnostics). */
  int pending() const;

 private:
  struct Shared {
    mutable std::mutex mutex;  // tickets and counters
    std::mutex io;             // held while a write runs
    std::uint64_t next = 0;
    std::map<std::string, std::uint64_t> newest;
    int pending = 0;
  };

  std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
  bg::LifetimePtr life_;
  ErrorHandler on_error_;
};

}  // namespace tv
