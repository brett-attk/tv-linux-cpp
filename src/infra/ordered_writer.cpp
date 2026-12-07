#include "infra/ordered_writer.hpp"

#include "infra/log.hpp"

#include <chrono>
#include <exception>

namespace tv {

OrderedWriter::OrderedWriter(bg::LifetimePtr life, ErrorHandler on_error)
    : life_(std::move(life)), on_error_(std::move(on_error)) {}

int OrderedWriter::pending() const {
  const std::lock_guard lock(shared_->mutex);
  return shared_->pending;
}

void OrderedWriter::write(const std::string& key, const std::string& what,
                          std::function<void()> work) {
  std::uint64_t ticket = 0;
  {
    const std::lock_guard lock(shared_->mutex);
    ticket = shared_->newest[key] = ++shared_->next;
    ++shared_->pending;
  }
  bg::run("save-" + what, [shared = shared_, life = life_, on_error = on_error_, key, what,
                           ticket, work = std::move(work)] {
    std::string failure;
    {
      const std::lock_guard io(shared->io);
      bool newest = false;
      {
        const std::lock_guard lock(shared->mutex);
        newest = shared->newest[key] == ticket;
      }
      if (newest) {
        const auto started = std::chrono::steady_clock::now();
        try {
          work();
          TV_LOG_DEBUG(log::kApp, "Saved {} in {} ms", what,
                       static_cast<long long>(
                           std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - started)
                               .count()));
        } catch (const std::exception& exc) {
          failure = exc.what();
          TV_LOG_ERROR(log::kApp, "Could not save {}: {}", what, log::describe(exc));
        } catch (...) {
          failure = "unknown error";
          TV_LOG_ERROR(log::kApp, "Could not save {}: unknown error", what);
        }
      } else {
        TV_LOG_TRACE(log::kApp, "Skipped an older save of {} (a newer one is queued)", what);
      }
    }
    {
      const std::lock_guard lock(shared->mutex);
      --shared->pending;
    }
    if (!failure.empty() && on_error && life) {
      bg::post(life, [on_error, what, failure] { on_error(what, failure); });
    }
  });
}

}  // namespace tv
