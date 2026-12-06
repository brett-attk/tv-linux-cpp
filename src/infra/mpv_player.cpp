#include "infra/mpv_player.hpp"

#include "infra/background.hpp"
#include "infra/log.hpp"
#include "infra/log_bridges.hpp"

#include <algorithm>
#include <chrono>
#include <clocale>
#include <cstring>
#include <future>
#include <stdexcept>

#include <mpv/client.h>

namespace tv {
namespace {

void set_option_string(mpv_handle* mpv, const char* name, const char* value) {
  mpv_set_option_string(mpv, name, value);
}

void set_property_string(mpv_handle* mpv, const char* name, const char* value) {
  const int rc = mpv_set_property_string(mpv, name, value);
  if (rc < 0) {
    TV_LOG_WARN(log::kMpv, "set {}={} failed: {}", name, value,
                mpv_error_string(rc));
  } else {
    TV_LOG_TRACE(log::kMpv, "set {}={}", name, value);
  }
}

const char* end_reason(int reason) {
  switch (reason) {
    case MPV_END_FILE_REASON_EOF:
      return "eof";
    case MPV_END_FILE_REASON_STOP:
      return "stop";
    case MPV_END_FILE_REASON_QUIT:
      return "quit";
    case MPV_END_FILE_REASON_ERROR:
      return "error";
    case MPV_END_FILE_REASON_REDIRECT:
      return "redirect";
    default:
      return "unknown";
  }
}

void log_mpv_message(const mpv_event_log_message& msg) {
  static spdlog::logger* const logger = log::get(log::kLibMpv).get();
  const log::Level lvl = log::level_from_mpv(msg.level ? msg.level : "");
  if (!logger->should_log(lvl)) {
    return;
  }
  std::string_view text = msg.text ? msg.text : "";
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.remove_suffix(1);
  }
  if (text.empty()) {
    return;
  }
  logger->log(lvl, "{}: {}", msg.prefix ? msg.prefix : "mpv", text);
}

}  // namespace

MpvPlayer::MpvPlayer(bool osc_enabled) : osc_enabled_(osc_enabled) {
  worker_ = std::thread([this] {
    log::set_thread_name("mpv-worker");
    run_worker();
  });
}

MpvPlayer::~MpvPlayer() { shutdown(); }

void MpvPlayer::run_worker() {
  while (true) {
    std::optional<Job> job;
    {
      std::unique_lock<std::mutex> lock(jobs_mutex_);
      jobs_cv_.wait(lock, [&] { return !jobs_.empty(); });
      job = std::move(jobs_.front());
      jobs_.pop();
    }
    if (!job) {
      break;
    }
    try {
      (*job)();
    } catch (const std::exception& exc) {
      TV_LOG_ERROR(log::kMpv, "mpv worker job failed: {}", log::describe(exc));
    } catch (...) {
      TV_LOG_ERROR(log::kMpv, "mpv worker job failed with an unknown exception");
    }
  }
}

void MpvPlayer::submit(Job job) {
  {
    std::lock_guard<std::mutex> lock(jobs_mutex_);
    if (stopping_) {
      return;
    }
    jobs_.push(std::move(job));
  }
  jobs_cv_.notify_one();
}

void MpvPlayer::attach(int64_t wid) {
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (player_ != nullptr || stopping_) {
      TV_LOG_DEBUG(log::kMpv, "attach(wid={}) ignored: {}", wid,
                   stopping_ ? "shutting down" : "already attached");
      return;
    }
    TV_LOG_DEBUG(log::kMpv, "Creating mpv for wid={}", wid);
    // GTK may have changed the process locale; libmpv requires C numerics.
    setlocale(LC_NUMERIC, "C");
    mpv_handle* mpv = mpv_create();
    if (!mpv) {
      throw std::runtime_error("mpv_create failed");
    }
    // Route libmpv's own log into ours; request only what will be kept.
    const char* mpv_level =
        log::mpv_request_level(log::level(log::kLibMpv));
    if (mpv_request_log_messages(mpv, mpv_level) < 0) {
      TV_LOG_WARN(log::kMpv, "mpv_request_log_messages({}) failed", mpv_level);
    }

    const std::string wid_str = std::to_string(wid);
    set_option_string(mpv, "wid", wid_str.c_str());
    set_option_string(mpv, "vo", "x11");
    set_option_string(mpv, "force-window", "no");
    set_option_string(mpv, "idle", "yes");
    set_option_string(mpv, "input-default-bindings", "yes");
    set_option_string(mpv, "input-vo-keyboard", "yes");
    set_option_string(mpv, "osc", osc_enabled_.load() ? "yes" : "no");
    set_option_string(mpv, "keepaspect", "yes");
    set_option_string(mpv, "keepaspect-window", "no");
    // Channels are direct streams (HDHomeRun, m3u8): never hand a failed
    // address to yt-dlp, which only re-requests it and delays the error ~10 s.
    set_option_string(mpv, "ytdl", "no");
    set_option_string(mpv, "cache", "yes");
    set_option_string(mpv, "demuxer-max-bytes", "8MiB");
    set_option_string(mpv, "demuxer-readahead-secs", "1.5");
    set_option_string(mpv, "volume", std::to_string(volume_.load()).c_str());

    if (const int rc = mpv_initialize(mpv); rc < 0) {
      mpv_terminate_destroy(mpv);
      throw std::runtime_error(std::string("mpv_initialize failed: ") +
                               mpv_error_string(rc));
    }

    mpv_observe_property(mpv, 0, "fullscreen", MPV_FORMAT_FLAG);
    player_ = mpv;
    events_stop_ = false;
    event_thread_ = std::thread([this, mpv] {
      log::set_thread_name("mpv-events");
      run_events(mpv);
    });
  }
  TV_LOG_INFO(log::kMpv, "mpv initialized (vo=x11, wid={})", wid);
  submit([this] { apply_audio_state(); });
  submit([this] { apply_osc(); });
}

void MpvPlayer::run_events(mpv_handle* mpv) {
  while (!events_stop_) {
    mpv_event* event = mpv_wait_event(mpv, 0.2);
    if (!event) {
      continue;
    }
    switch (event->event_id) {
      case MPV_EVENT_NONE:
        continue;
      case MPV_EVENT_SHUTDOWN:
        TV_LOG_DEBUG(log::kMpv, "mpv event: shutdown");
        return;
      case MPV_EVENT_LOG_MESSAGE:
        if (event->data) {
          log_mpv_message(*static_cast<mpv_event_log_message*>(event->data));
        }
        continue;
      case MPV_EVENT_START_FILE:
        TV_LOG_DEBUG(log::kMpv, "mpv event: start-file");
        break;
      case MPV_EVENT_FILE_LOADED:
        TV_LOG_INFO(log::kMpv, "Stream loaded");
        break;
      case MPV_EVENT_END_FILE:
        if (const auto* end = static_cast<mpv_event_end_file*>(event->data)) {
          if (end->reason == MPV_END_FILE_REASON_ERROR) {
            TV_LOG_WARN(log::kMpv, "Playback ended with error: {}",
                        mpv_error_string(end->error));
          } else {
            TV_LOG_DEBUG(log::kMpv, "mpv event: end-file ({})",
                         end_reason(end->reason));
          }
        }
        break;
      case MPV_EVENT_COMMAND_REPLY:
        if (event->error < 0) {
          TV_LOG_WARN(log::kMpv, "mpv async command failed: {}",
                      mpv_error_string(event->error));
        }
        break;
      default:
        TV_LOG_TRACE(log::kMpv, "mpv event: {}",
                     mpv_event_name(event->event_id));
        break;
    }
    if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
      auto* prop = static_cast<mpv_event_property*>(event->data);
      if (prop && prop->name && std::strcmp(prop->name, "fullscreen") == 0 &&
          prop->format == MPV_FORMAT_FLAG && prop->data) {
        const bool enabled = *static_cast<int*>(prop->data) != 0;
        TV_LOG_DEBUG(log::kMpv, "mpv property fullscreen={}", enabled);
        fullscreen_ = enabled;
        FullscreenHandler handler;
        {
          std::lock_guard<std::mutex> lock(lock_);
          handler = on_fullscreen_;
        }
        if (handler) {
          handler(enabled);
        }
      }
    }
  }
}

void MpvPlayer::set_fullscreen_handler(FullscreenHandler handler) {
  std::lock_guard<std::mutex> lock(lock_);
  on_fullscreen_ = std::move(handler);
}

void MpvPlayer::play(const std::string& url) {
  int gen = 0;
  {
    std::lock_guard<std::mutex> lock(lock_);
    media_url_ = url;
    ++media_gen_;
    gen = media_gen_;
  }
  submit([this, gen] { apply_media(gen); });
}

void MpvPlayer::stop() {
  int gen = 0;
  {
    std::lock_guard<std::mutex> lock(lock_);
    media_url_.reset();
    ++media_gen_;
    gen = media_gen_;
  }
  submit([this, gen] { apply_media(gen); });
}

void MpvPlayer::apply_media(int gen) {
  std::optional<std::string> url;
  mpv_handle* player = nullptr;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (gen != media_gen_) {
      return;
    }
    url = media_url_;
    player = player_;
  }
  if (!player) {
    TV_LOG_DEBUG(log::kMpv, "Media change (gen {}) before mpv is attached",
                 gen);
    return;
  }
  if (url) {
    TV_LOG_DEBUG(log::kMpv, "loadfile {} (gen {})", *url, gen);
    const char* args[] = {"loadfile", url->c_str(), "replace", nullptr};
    if (const int rc = mpv_command_async(player, 0, args); rc < 0) {
      TV_LOG_WARN(log::kMpv, "mpv async loadfile failed ({}); trying sync",
                  mpv_error_string(rc));
      mpv_command(player, args);
    }
  } else {
    TV_LOG_DEBUG(log::kMpv, "stop (gen {})", gen);
    const char* args[] = {"stop", nullptr};
    if (const int rc = mpv_command_async(player, 0, args); rc < 0) {
      TV_LOG_WARN(log::kMpv, "mpv async stop failed ({}); trying sync",
                  mpv_error_string(rc));
      mpv_command(player, args);
    }
  }
}

void MpvPlayer::set_volume(int volume) {
  volume_ = std::clamp(volume, 0, 100);
  submit([this] { apply_audio_state(); });
}

int MpvPlayer::volume_up(int step) {
  set_volume(volume_ + step);
  return volume_;
}

int MpvPlayer::volume_down(int step) {
  set_volume(volume_ - step);
  return volume_;
}

bool MpvPlayer::set_mute(bool muted) {
  muted_ = muted;
  submit([this] { apply_audio_state(); });
  return muted_;
}

bool MpvPlayer::mute_toggle() { return set_mute(!muted_.load()); }

void MpvPlayer::apply_audio_state() {
  mpv_handle* player = nullptr;
  int volume = 0;
  bool muted = false;
  {
    std::lock_guard<std::mutex> lock(lock_);
    player = player_;
    volume = volume_;
    muted = muted_;
  }
  if (!player) {
    return;
  }
  TV_LOG_TRACE(log::kMpv, "audio volume={} mute={}", volume, muted);
  double vol = volume;
  mpv_set_property(player, "volume", MPV_FORMAT_DOUBLE, &vol);
  int mute = muted ? 1 : 0;
  mpv_set_property(player, "mute", MPV_FORMAT_FLAG, &mute);
}

bool MpvPlayer::set_osc_enabled(bool enabled) {
  osc_enabled_ = enabled;
  submit([this] { apply_osc(); });
  return osc_enabled_;
}

void MpvPlayer::apply_osc() {
  mpv_handle* player = nullptr;
  bool osc_enabled = true;
  {
    std::lock_guard<std::mutex> lock(lock_);
    player = player_;
    osc_enabled = osc_enabled_;
  }
  if (!player) {
    return;
  }
  set_property_string(player, "osc", osc_enabled ? "yes" : "no");
  if (osc_enabled) {
    const char* args[] = {"script-message", "osc-visibility", "auto", "no-osd",
                          nullptr};
    mpv_command(player, args);
  } else {
    const char* args[] = {"script-message", "osc-visibility", "never", "no-osd",
                          nullptr};
    mpv_command(player, args);
  }
}

void MpvPlayer::set_fullscreen(bool enabled) {
  fullscreen_ = enabled;
  submit([this, enabled] { apply_fullscreen(enabled); });
}

void MpvPlayer::apply_fullscreen(bool enabled) {
  mpv_handle* player = nullptr;
  {
    std::lock_guard<std::mutex> lock(lock_);
    player = player_;
  }
  if (!player) {
    return;
  }
  TV_LOG_DEBUG(log::kMpv, "set fullscreen={}", enabled);
  int flag = enabled ? 1 : 0;
  mpv_set_property(player, "fullscreen", MPV_FORMAT_FLAG, &flag);
}

bool MpvPlayer::toggle_fullscreen() {
  set_fullscreen(!fullscreen_);
  return fullscreen_;
}

double MpvPlayer::estimated_fps() {
  auto promise = std::make_shared<std::promise<double>>();
  auto future = promise->get_future();
  submit([this, promise] {
    mpv_handle* player = nullptr;
    {
      std::lock_guard<std::mutex> lock(lock_);
      player = player_;
    }
    double value = 0.0;
    if (player &&
        mpv_get_property(player, "estimated-vf-fps", MPV_FORMAT_DOUBLE,
                         &value) < 0) {
      value = 0.0;
    }
    try {
      promise->set_value(value);
    } catch (...) {
    }
  });
  if (future.wait_for(std::chrono::milliseconds(200)) !=
      std::future_status::ready) {
    return 0.0;
  }
  return future.get();
}

int64_t MpvPlayer::frame_drop_count() {
  auto promise = std::make_shared<std::promise<int64_t>>();
  auto future = promise->get_future();
  submit([this, promise] {
    mpv_handle* player = nullptr;
    {
      std::lock_guard<std::mutex> lock(lock_);
      player = player_;
    }
    int64_t value = 0;
    if (player &&
        mpv_get_property(player, "frame-drop-count", MPV_FORMAT_INT64,
                         &value) < 0) {
      value = 0;
    }
    try {
      promise->set_value(value);
    } catch (...) {
    }
  });
  if (future.wait_for(std::chrono::milliseconds(200)) !=
      std::future_status::ready) {
    return 0;
  }
  return future.get();
}

void MpvPlayer::shutdown() {
  if (stopping_.exchange(true)) {
    return;
  }
  TV_LOG_DEBUG(log::kMpv, "Shutting down mpv");
  const auto started = std::chrono::steady_clock::now();
  {
    std::lock_guard<std::mutex> lock(lock_);
    media_url_.reset();
    ++media_gen_;
  }
  events_stop_ = true;

  // Shared so the worker job never captures stack locals by reference.
  auto handle_out = std::make_shared<mpv_handle*>(nullptr);
  auto quit_done = std::make_shared<std::promise<void>>();
  std::future<void> quit_future = quit_done->get_future();

  {
    std::lock_guard<std::mutex> lock(jobs_mutex_);
    jobs_.push([this, handle_out, quit_done] {
      {
        std::lock_guard<std::mutex> guard(lock_);
        *handle_out = player_;
        player_ = nullptr;
      }
      if (*handle_out) {
        const char* args[] = {"quit", nullptr};
        mpv_command(*handle_out, args);
      }
      try {
        quit_done->set_value();
      } catch (...) {
        // promise already satisfied
      }
    });
    jobs_.push(std::nullopt);
  }
  jobs_cv_.notify_all();

  const bool quit_ok = quit_future.wait_for(std::chrono::milliseconds(1500)) !=
                       std::future_status::timeout;

  // Event thread must stop before terminate_destroy (it wakes every 200 ms).
  if (event_thread_.joinable()) {
    event_thread_.join();
  }

  if (!quit_ok) {
    // The worker is stuck inside libmpv, possibly holding the handle. Do not
    // destroy the handle under it and do not wait for it: leave both to the
    // OS and have main() exit without running static destructors.
    TV_LOG_ERROR(log::kMpv, "mpv did not quit within 1.5 s; abandoning it");
    bg::note_unclean_shutdown("mpv did not quit");
    if (worker_.joinable()) {
      worker_.detach();
    }
    return;
  }

  if (*handle_out) {
    mpv_terminate_destroy(*handle_out);
    *handle_out = nullptr;
  } else {
    // Quit job may not have run; clear any leftover under the lock.
    mpv_handle* leftover = nullptr;
    {
      std::lock_guard<std::mutex> lock(lock_);
      leftover = player_;
      player_ = nullptr;
    }
    if (leftover) {
      mpv_terminate_destroy(leftover);
    }
  }

  if (worker_.joinable()) {
    worker_.join();
  }
  TV_LOG_DEBUG(log::kMpv, "mpv shut down in {} ms",
               std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - started)
                   .count());
}

}  // namespace tv
