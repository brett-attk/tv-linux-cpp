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

/**
 * The "media" a text card is drawn on: no-signal snow. Black-and-white noise that
 * changes every frame, made small (mpv scales it up, which also gives it a
 * slightly soft, analog look) so it costs next to nothing to decode.
 */
constexpr const char* kCardUrl =
    "av://lavfi:color=c=0x707070:s=480x270:r=24,noise=c0s=90:c0f=t+u";  // luma only: B&W
constexpr const char* kCardOverlayId = "47";
constexpr const char* kPanelOverlayId = "48";
/**
 * A cover is fitted into the left of the window, leaving the right free for
 * the track panel (render_track_card: x 690-1230 of 1280) whatever the
 * window's shape, with some room above and below.
 */
constexpr const char* kCoverMarginRight = "0.49";
constexpr const char* kCoverMarginTopBottom = "0.12";
constexpr const char* kCoverMarginLeft = "0.03";
constexpr const char* kLiveSection = "tvcpp-live";

// Live TV: every default binding that pauses, seeks, steps, changes speed or
// moves in the playlist. (The OSC seek bar is hidden separately.)
constexpr const char* kLiveBindings =
    "SPACE ignore\np ignore\nP ignore\nPLAY ignore\nPAUSE ignore\n"
    "PLAYPAUSE ignore\nPLAYONLY ignore\nPAUSEONLY ignore\nSTOP ignore\n"
    "MBTN_RIGHT ignore\nRIGHT ignore\nLEFT ignore\nUP ignore\nDOWN ignore\n"
    "Shift+RIGHT ignore\nShift+LEFT ignore\nShift+UP ignore\nShift+DOWN ignore\n"
    "Ctrl+RIGHT ignore\nCtrl+LEFT ignore\nAlt+RIGHT ignore\nAlt+LEFT ignore\n"
    "Ctrl+Shift+LEFT ignore\nCtrl+Shift+RIGHT ignore\n"
    "PGUP ignore\nPGDWN ignore\nShift+PGUP ignore\nShift+PGDWN ignore\n"
    "[ ignore\n] ignore\n{ ignore\n} ignore\nBS ignore\n. ignore\n, ignore\n"
    "< ignore\n> ignore\nENTER ignore\nKP_ENTER ignore\nl ignore\nL ignore\n"
    "WHEEL_UP ignore\nWHEEL_DOWN ignore\nWHEEL_LEFT ignore\nWHEEL_RIGHT ignore\n"
    "FORWARD ignore\nREWIND ignore\nNEXT ignore\nPREV ignore\n"
    "MBTN_BACK ignore\nMBTN_FORWARD ignore\nq ignore\nQ ignore\n";

/** "12.345" regardless of the process locale (GTK may change LC_NUMERIC). */
std::string format_seconds(double seconds) {
  const auto ms = static_cast<long long>(std::max(0.0, seconds) * 1000.0 + 0.5);
  std::string frac = std::to_string(ms % 1000);
  frac.insert(0, 3 - frac.size(), '0');
  return std::to_string(ms / 1000) + "." + frac;
}

/** mpv_command, logging a failure (these are best effort). */
void run_command(mpv_handle* mpv, const char** args) {
  if (const int rc = mpv_command(mpv, args); rc < 0) {
    TV_LOG_WARN(log::kMpv, "mpv command '{}' failed: {}", args[0], mpv_error_string(rc));
  }
}

void set_string_list(mpv_handle* mpv, const char* name, const std::vector<std::string>& values) {
  std::vector<mpv_node> items(values.size());
  for (std::size_t i = 0; i < values.size(); ++i) {
    items[i].format = MPV_FORMAT_STRING;
    items[i].u.string = const_cast<char*>(values[i].c_str());
  }
  mpv_node_list list{};
  list.num = static_cast<int>(items.size());
  list.values = items.data();
  mpv_node node{};
  node.format = MPV_FORMAT_NODE_ARRAY;
  node.u.list = &list;
  if (const int rc = mpv_set_property(mpv, name, MPV_FORMAT_NODE, &node); rc < 0) {
    TV_LOG_WARN(log::kMpv, "set {} failed: {}", name, mpv_error_string(rc));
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
    // Subtitles start off, even when a file marks a track as default
    // (Jellyfin episodes often do); mpv's `j` key still turns them on.
    set_option_string(mpv, "sid", "no");
    // Music channels pass their album cover as an external file.
    set_option_string(mpv, "audio-display", "external-first");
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
    mpv_observe_property(mpv, 0, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv, 0, "speed", MPV_FORMAT_DOUBLE);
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
  bool awaiting_restart = false;  // between file-loaded and the first frame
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
        // Report "loaded" once playback really starts: the start= seek runs
        // after file-loaded, so time-pos is only meaningful from here on.
        awaiting_restart = true;
        break;
      case MPV_EVENT_PLAYBACK_RESTART:
        if (awaiting_restart) {
          awaiting_restart = false;
          emit_media(MediaEvent::Kind::Loaded);
        }
        break;
      case MPV_EVENT_END_FILE:
        if (const auto* end = static_cast<mpv_event_end_file*>(event->data)) {
          if (end->reason == MPV_END_FILE_REASON_ERROR) {
            TV_LOG_WARN(log::kMpv, "Playback ended with error: {}",
                        mpv_error_string(end->error));
            emit_media(MediaEvent::Kind::Failed, mpv_error_string(end->error));
          } else {
            TV_LOG_DEBUG(log::kMpv, "mpv event: end-file ({})",
                         end_reason(end->reason));
            if (end->reason == MPV_END_FILE_REASON_EOF) {
              emit_media(MediaEvent::Kind::Ended);
            }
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
    if (event->event_id == MPV_EVENT_PROPERTY_CHANGE && live_) {
      // Live TV: undo any pause or speed change that slipped past the bindings.
      auto* prop = static_cast<mpv_event_property*>(event->data);
      if (prop && prop->name && prop->data) {
        if (std::strcmp(prop->name, "pause") == 0 && prop->format == MPV_FORMAT_FLAG &&
            *static_cast<int*>(prop->data) != 0) {
          TV_LOG_DEBUG(log::kMpv, "Live channel: resuming after pause");
          int no = 0;
          mpv_set_property_async(mpv, 0, "pause", MPV_FORMAT_FLAG, &no);
        } else if (std::strcmp(prop->name, "speed") == 0 &&
                   prop->format == MPV_FORMAT_DOUBLE &&
                   *static_cast<double*>(prop->data) != 1.0) {
          TV_LOG_DEBUG(log::kMpv, "Live channel: restoring normal speed");
          double one = 1.0;
          mpv_set_property_async(mpv, 0, "speed", MPV_FORMAT_DOUBLE, &one);
        }
      }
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

void MpvPlayer::set_media_handler(MediaHandler handler) {
  std::lock_guard<std::mutex> lock(lock_);
  on_media_ = std::move(handler);
}

void MpvPlayer::emit_media(MediaEvent::Kind kind, std::string message) {
  MediaHandler handler;
  MediaEvent event;
  event.kind = kind;
  event.message = std::move(message);
  {
    std::lock_guard<std::mutex> lock(lock_);
    handler = on_media_;
    event.gen = media_gen_;
  }
  if (handler) {
    handler(event);
  }
}

int MpvPlayer::play(const std::string& url, const PlayOptions& options) {
  int gen = 0;
  {
    std::lock_guard<std::mutex> lock(lock_);
    media_url_ = url;
    media_options_ = options;
    card_text_.reset();
    overlay_text_.reset();
    live_ = options.live;
    ++media_gen_;
    gen = media_gen_;
  }
  submit([this, gen] { apply_media(gen); });
  return gen;
}

int MpvPlayer::show_card(const std::string& ass_text) {
  int gen = 0;
  bool reload = true;
  {
    std::lock_guard<std::mutex> lock(lock_);
    reload = !card_text_.has_value();
    card_text_ = ass_text;
    overlay_text_.reset();
    if (reload) {
      media_url_ = kCardUrl;
      media_options_ = PlayOptions{};
      media_options_.live = true;
      live_ = true;
      ++media_gen_;
    }
    gen = media_gen_;
  }
  submit([this, gen] { apply_media(gen); });
  return gen;
}

void MpvPlayer::set_overlay(std::optional<std::string> ass_text) {
  {
    std::lock_guard<std::mutex> lock(lock_);
    overlay_text_ = std::move(ass_text);
  }
  submit([this] { apply_overlay(); });
}

void MpvPlayer::apply_overlay() {
  std::optional<std::string> text;
  mpv_handle* player = nullptr;
  {
    std::lock_guard<std::mutex> lock(lock_);
    text = overlay_text_;
    player = player_;
  }
  if (!player) {
    return;
  }
  if (text) {
    const char* args[] = {"osd-overlay", kPanelOverlayId, "ass-events", text->c_str(),
                          "1280", "720", nullptr};
    run_command(player, args);
  } else {
    const char* args[] = {"osd-overlay", kPanelOverlayId, "none", "", nullptr};
    run_command(player, args);
  }
}

void MpvPlayer::stop() {
  int gen = 0;
  {
    std::lock_guard<std::mutex> lock(lock_);
    media_url_.reset();
    media_options_ = PlayOptions{};
    card_text_.reset();
    overlay_text_.reset();
    live_ = false;
    ++media_gen_;
    gen = media_gen_;
  }
  submit([this, gen] { apply_media(gen); });
}

std::string MpvPlayer::card_escape(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '\\':
        out.push_back('/');
        break;
      case '{':
        out.push_back('(');
        break;
      case '}':
        out.push_back(')');
        break;
      case '\n':
      case '\r':
        out.push_back(' ');
        break;
      default:
        out.push_back(c);
    }
  }
  return out;
}

void MpvPlayer::seek_to(double seconds) {
  submit([this, seconds] {
    mpv_handle* player = nullptr;
    {
      std::lock_guard<std::mutex> lock(lock_);
      player = player_;
    }
    if (!player) {
      return;
    }
    const std::string target = format_seconds(seconds);
    TV_LOG_DEBUG(log::kMpv, "seek to {} s", target);
    const char* args[] = {"seek", target.c_str(), "absolute", nullptr};
    mpv_command_async(player, 0, args);
  });
}

void MpvPlayer::query_position(PositionHandler done) {
  submit([this, done = std::move(done)] {
    mpv_handle* player = nullptr;
    {
      std::lock_guard<std::mutex> lock(lock_);
      player = player_;
    }
    double value = 0.0;
    if (player && mpv_get_property(player, "time-pos", MPV_FORMAT_DOUBLE, &value) >= 0) {
      done(value);
    } else {
      done(std::nullopt);
    }
  });
}

void MpvPlayer::apply_live(mpv_handle* player, bool live) {
  if (live == live_applied_) {
    return;
  }
  live_applied_ = live;
  TV_LOG_DEBUG(log::kMpv, "live mode {}", live ? "on" : "off");
  if (live) {
    const char* define[] = {"define-section", kLiveSection, kLiveBindings, "force", nullptr};
    run_command(player, define);
    const char* enable[] = {"enable-section", kLiveSection, nullptr};
    run_command(player, enable);
  } else {
    const char* disable[] = {"disable-section", kLiveSection, nullptr};
    run_command(player, disable);
  }
  apply_osc();
}

void MpvPlayer::apply_media(int gen) {
  std::optional<std::string> url;
  PlayOptions options;
  std::optional<std::string> card;
  mpv_handle* player = nullptr;
  {
    std::lock_guard<std::mutex> lock(lock_);
    if (gen != media_gen_) {
      return;
    }
    url = media_url_;
    options = media_options_;
    card = card_text_;
    player = player_;
  }
  if (!player) {
    TV_LOG_DEBUG(log::kMpv, "Media change (gen {}) before mpv is attached",
                 gen);
    return;
  }

  apply_overlay();  // a new media drops the panel unless set again after it

  // The card overlay: drawn while a card is the media, removed otherwise.
  if (card) {
    const char* overlay[] = {"osd-overlay", kCardOverlayId, "ass-events", card->c_str(),
                             "1280", "720", nullptr};
    run_command(player, overlay);
    if (card_loaded_) {
      return;  // text update only; the black background keeps playing
    }
  } else if (card_loaded_ || !url) {
    const char* clear[] = {"osd-overlay", kCardOverlayId, "none", "", nullptr};
    run_command(player, clear);
  }
  card_loaded_ = card.has_value() && url.has_value();
  apply_live(player, url.has_value() && options.live);

  if (url) {
    // Per-media settings, always reset so nothing carries over to the next.
    set_property_string(player, "start",
                        options.start ? format_seconds(*options.start).c_str() : "none");
    set_string_list(player, "http-header-fields", options.headers);
    const bool cover = !options.cover_url.empty();
    set_string_list(player, "cover-art-files",
                    cover ? std::vector<std::string>{options.cover_url} : std::vector<std::string>{});
    set_property_string(player, "video-margin-ratio-left", cover ? kCoverMarginLeft : "0");
    set_property_string(player, "video-margin-ratio-right", cover ? kCoverMarginRight : "0");
    set_property_string(player, "video-margin-ratio-top", cover ? kCoverMarginTopBottom : "0");
    set_property_string(player, "video-margin-ratio-bottom", cover ? kCoverMarginTopBottom : "0");
    TV_LOG_DEBUG(log::kMpv, "loadfile {} (gen {}{}{}{})", *url, gen,
                 options.start ? ", start " + format_seconds(*options.start) : "",
                 options.live ? ", live" : "", cover ? ", cover art" : "");
    const char* args[] = {"loadfile", url->c_str(), "replace", nullptr};
    if (const int rc = mpv_command_async(player, 0, args); rc < 0) {
      TV_LOG_WARN(log::kMpv, "mpv async loadfile failed ({}); trying sync",
                  mpv_error_string(rc));
      mpv_command(player, args);
    }
  } else {
    TV_LOG_DEBUG(log::kMpv, "stop (gen {})", gen);
    set_string_list(player, "http-header-fields", {});
    set_string_list(player, "cover-art-files", {});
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
  // Live channels hide the OSC: its seek bar would allow scrubbing.
  if (osc_enabled && !live_) {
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
