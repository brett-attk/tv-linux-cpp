#pragma once

#include "infra/play_options.hpp"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>

struct mpv_handle;

namespace tv {

class MpvPlayer {
 public:
  using FullscreenHandler = std::function<void(bool)>;
  /** Runs on mpv's event thread; post to the UI thread before touching it. */
  using MediaHandler = std::function<void(const MediaEvent&)>;
  using PositionHandler = std::function<void(std::optional<double>)>;

  explicit MpvPlayer(bool osc_enabled = true);
  ~MpvPlayer();

  MpvPlayer(const MpvPlayer&) = delete;
  MpvPlayer& operator=(const MpvPlayer&) = delete;

  bool ready() const {
    std::lock_guard<std::mutex> lock(lock_);
    return player_ != nullptr;
  }

  void attach(int64_t wid);
  /** Returns the media generation reported back in MediaEvents. */
  int play(const std::string& url, const PlayOptions& options = {});
  /**
   * Shows `ass_text` (ASS override tags allowed; see card_escape) centered on
   * black, as a live "media" (nothing to pause or seek). If a card is already
   * showing only the text changes and the generation stays the same.
   */
  int show_card(const std::string& ass_text);
  /**
   * An ASS text panel over whatever is playing (a music channel's track
   * card); nullopt removes it. play(), show_card() and stop() remove it too,
   * so set it after play().
   */
  void set_overlay(std::optional<std::string> ass_text);
  void stop();
  /** Jumps to `seconds` into the current file (used to stay on schedule). */
  void seek_to(double seconds);
  /** Reads time-pos on the worker thread; `done` runs there (nullopt if none). */
  void query_position(PositionHandler done);
  void set_media_handler(MediaHandler handler);
  /** Makes text safe inside an ASS card: braces and backslashes neutralised. */
  static std::string card_escape(const std::string& text);

  void set_volume(int volume);
  int volume_up(int step = 5);
  int volume_down(int step = 5);
  bool set_mute(bool muted);
  bool mute_toggle();

  bool set_osc_enabled(bool enabled);
  bool osc_enabled() const { return osc_enabled_; }
  int volume() const { return volume_; }
  bool muted() const { return muted_; }

  void set_fullscreen(bool enabled);
  bool toggle_fullscreen();
  void set_fullscreen_handler(FullscreenHandler handler);

  /** Frame rate and dropped frames, as mpv reports them (0 when unknown). */
  struct Metrics {
    double fps = 0.0;
    int64_t drops = 0;
  };
  using MetricsHandler = std::function<void(Metrics)>;
  /**
   * Reads mpv's estimated-vf-fps and frame-drop-count on the player worker
   * and calls `done` there (never on the UI thread, which never waits for it).
   */
  void query_metrics(MetricsHandler done);

  void shutdown();

 private:
  using Job = std::function<void()>;

  void run_worker();
  void submit(Job job);
  void apply_media(int gen);
  void apply_overlay();
  void apply_live(mpv_handle* player, bool live);
  void emit_media(MediaEvent::Kind kind, std::string message = {});
  void apply_audio_state();
  void apply_osc();
  void apply_fullscreen(bool enabled);

  void run_events(mpv_handle* mpv);

  mpv_handle* player_ = nullptr;
  FullscreenHandler on_fullscreen_;
  MediaHandler on_media_;
  // Written on the UI thread, read on the worker and event threads.
  std::atomic<int> volume_{80};
  std::atomic<bool> muted_{false};
  std::atomic<bool> fullscreen_{false};
  std::atomic<bool> osc_enabled_{true};

  mutable std::mutex lock_;
  std::optional<std::string> media_url_;
  PlayOptions media_options_;
  std::optional<std::string> card_text_;  // set while a card is the media
  std::optional<std::string> overlay_text_;  // panel over the media
  int media_gen_ = 0;
  // Worker thread only: what mpv currently has loaded.
  bool card_loaded_ = false;
  bool live_applied_ = false;
  // Read by the event thread to enforce live mode.
  std::atomic<bool> live_{false};

  std::mutex jobs_mutex_;
  std::condition_variable jobs_cv_;
  std::queue<std::optional<Job>> jobs_;
  std::thread worker_;
  std::thread event_thread_;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> events_stop_{false};
};

}  // namespace tv
