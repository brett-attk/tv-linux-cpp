#pragma once

#include "infra/mpv_player.hpp"
#include "infra/ui_watchdog.hpp"
#include "model/channel.hpp"
#include "model/channel_store.hpp"
#include "model/settings.hpp"
#include "presenter/guide_controller.hpp"
#include "presenter/signal_controller.hpp"
#include "presenter/virtual_controller.hpp"

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <gdkmm.h>

namespace tv {

class MainWindow;
class GuideGridWindow;

class MainPresenter {
 public:
  explicit MainPresenter(MainWindow& window);
  ~MainPresenter();

  void play_requested(const std::string& channel_id);
  void stop_playback();
  void change_channel(int delta);
  void add_channel();
  void import_channels();
  /** Settings → Refresh Guide and Signal Data. */
  void refresh_channel_data();
  void edit_channel();
  void toggle_favorite();
  void remove_channel();
  /** Context menu → Rebuild Schedule (virtual channels). */
  void rebuild_schedule();
  /** Settings → Jellyfin Server…: sign in or out. */
  void jellyfin_server();
  /** Settings → New Virtual Channel… (video, from Jellyfin) */
  void new_virtual_channel();
  /** Settings → Navidrome Server…: sign in or out. */
  void navidrome_server();
  /** Settings → New Music Channel… (from Navidrome) */
  void new_music_channel();
  /** View → TV Guide (G). */
  void show_guide();
  void show_about_dialog();
  void volume_up();
  void volume_down();
  void mute_toggled(bool muted);
  void osc_toggled(bool enabled);
  void fullscreen_clicked();

 private:
  /** Saves whether `device_base` may share its ID for the online TV guide. */
  void set_guide_consent(const std::string& device_base, bool agreed);
  void on_video_realize();
  void reload_list(const std::optional<std::string>& select_id = std::nullopt);
  std::optional<Channel> selected_channel() const;
  /** Asks the user to sign in to `kind`'s server if needed; true once signed in. */
  bool ensure_signed_in(Provider kind);
  void new_channel(Provider kind);
  void edit_virtual_channel(const Channel& channel);
  /** The channels that are not virtual (for the HDHomeRun guide and signal). */
  std::vector<Channel> stream_channels() const;
  void play_channel(const Channel& channel);
  void on_mute_key();
  void set_ui_fullscreen(bool enabled);
  bool on_window_state(GdkEventWindowState* event);
  bool on_key_press(GdkEventKey* event);

  std::pair<int, int> snapshot_window_size() const;
  bool restore_window_size(std::pair<int, int> size);
  void schedule_size_restore(std::pair<int, int> size, bool delayed);

  // Logs any stall of the UI thread (see infra/ui_watchdog.hpp).
  UiWatchdog watchdog_;
  MainWindow& window_;
  AppSettings settings_;
  ChannelStore store_;
  MpvPlayer player_;
  std::optional<Channel> current_;
  JellyfinAuth jellyfin_auth_;
  NavidromeAuth navidrome_auth_;
  bool ui_fullscreen_ = false;
  bool player_ready_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();
  // Last member: destroyed first, while the views it updates still exist.
  std::unique_ptr<GuideController> guide_;
  std::unique_ptr<SignalController> signal_;
  std::unique_ptr<VirtualController> virtual_;
  // Declared last: destroyed first, while the controllers it reads still exist.
  std::unique_ptr<GuideGridWindow> guide_window_;
};

}  // namespace tv
