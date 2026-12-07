#include "infra/perf.hpp"

#include "infra/log.hpp"
#include "infra/mpv_player.hpp"
#include "infra/ui_watchdog.hpp"

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include <glibmm.h>

namespace tv {
namespace perf {
namespace {

std::mutex g_mutex;
bool g_marked = false;
Clock::time_point g_start{};
std::atomic<bool> g_ready_emitted{false};
sigc::connection g_metrics_conn;
MpvPlayer* g_player = nullptr;
UiWatchdog* g_watchdog = nullptr;

bool env_truthy(const char* value) {
  if (!value || value[0] == '\0') {
    return false;
  }
  std::string lower(value);
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return lower != "0" && lower != "false" && lower != "no" && lower != "off";
}

bool on_metrics_tick() {
  MpvPlayer* player = nullptr;
  UiWatchdog* watchdog = nullptr;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    player = g_player;
    watchdog = g_watchdog;
  }
  if (!player || !enabled()) {
    return false;
  }
  // Read on the player worker and printed from there: the UI thread never
  // waits for mpv, so measuring does not cause the hitches it measures.
  player->query_metrics([](MpvPlayer::Metrics m) {
    std::fprintf(stdout, "PERF_MPV fps=%.3f drops=%lld\n", m.fps,
                 static_cast<long long>(m.drops));
    std::fflush(stdout);
  });
  if (watchdog) {
    std::fprintf(stdout, "PERF_STALL max_ms=%lld over_budget=%d budget_ms=%lld\n",
                 watchdog->max_late_ms(), watchdog->late_beats(),
                 static_cast<long long>(watchdog->budget().count()));
    std::fflush(stdout);
  }
  return true;
}

}  // namespace

bool enabled() {
  return env_truthy(std::getenv("TV_CPP_PERF"));
}

void mark_start() {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_start = Clock::now();
  g_marked = true;
}

Clock::time_point start_time() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_start;
}

int64_t elapsed_ms() {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_marked) {
    return 0;
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() -
                                                              g_start)
      .count();
}

std::string channel_url() {
  const char* value = std::getenv("TV_CPP_PERF_CHANNEL_URL");
  return value ? std::string(value) : std::string();
}

void on_player_ready(MpvPlayer& player, UiWatchdog& watchdog) {
  if (!enabled()) {
    TV_LOG_DEBUG(log::kPerf, "TV_CPP_PERF not enabled; skipping PERF_READY");
    return;
  }
  if (g_ready_emitted.exchange(true)) {
    return;
  }

  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_player = &player;
    g_watchdog = &watchdog;
  }
  watchdog.reset_lateness();  // the budget covers playback, not window start-up

  // Ensure harness can see lines immediately when stdout is redirected.
  setvbuf(stdout, nullptr, _IOLBF, 0);

  const int64_t ms = elapsed_ms();
  std::fprintf(stdout, "PERF_READY t_ms=%lld\n", static_cast<long long>(ms));
  std::fflush(stdout);
  TV_LOG_INFO(log::kPerf, "PERF_READY t_ms={}", ms);

  if (g_metrics_conn) {
    g_metrics_conn.disconnect();
  }
  g_metrics_conn = Glib::signal_timeout().connect_seconds(
      [] { return on_metrics_tick(); }, 1);
}

void shutdown() {
  if (g_metrics_conn) {
    g_metrics_conn.disconnect();
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_player = nullptr;
  g_watchdog = nullptr;
}

}  // namespace perf
}  // namespace tv
