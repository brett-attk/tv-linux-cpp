#pragma once

#include "infra/mpv_player.hpp"
#include "infra/ordered_writer.hpp"
#include "view/connection_hooks.hpp"
#include "infra/ui_watchdog.hpp"
#include "model/channel.hpp"
#include "model/channel_store.hpp"
#include "model/settings.hpp"
#include "presenter/guide_controller.hpp"
#include "presenter/signal_controller.hpp"
#include "presenter/virtual_controller.hpp"
#include "view/connections_dialog.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gdkmm.h>

namespace tv {

class MainWindow;
class GuideGridWindow;

class MainPresenter {
 public:
  /** `hooks` replace Manage Connections' network access (tests); empty: the real one. */
  explicit MainPresenter(MainWindow& window, ConnectionHooks hooks = {});
  ~MainPresenter();

  void play_requested(const std::string& channel_id);
  void stop_playback();
  void change_channel(int delta);
  /** Settings → Manage Connections…: HDHomeRun, Jellyfin and Navidrome. */
  void manage_connections();
  /** Settings → Refresh Guide and Signal Data. */
  void refresh_channel_data();
  void edit_channel();
  void toggle_favorite();
  void remove_channel();
  /** Context menu → Rebuild Schedule (virtual channels). */
  void rebuild_schedule();
  /** Settings → Add Virtual Channel…: video (Jellyfin) or music (Navidrome). */
  void add_virtual_channel();
  /** View → TV Guide (G). */
  void show_guide();
  void show_about_dialog();
  void volume_up();
  void volume_down();
  void mute_toggled(bool muted);
  void osc_toggled(bool enabled);
  void fullscreen_clicked();

 private:
  /** Manage Connections, opened on `tab` over `parent` (default: the main window). */
  // Wiring, called once from the constructor.
  void make_guide();
  void make_signal();
  void make_virtual();

  void open_connections(ConnectionsDialog::Tab tab, Gtk::Window* parent = nullptr);
  /** Manage Connections' tabs: what each shows and what its actions do. */
  HdhrPanel::Config hdhr_config();
  ServerLoginPanel::Config jellyfin_config();
  ServerLoginPanel::Config navidrome_config();
  ServerLoginPanel::State jellyfin_state() const;
  ServerLoginPanel::State navidrome_state() const;
  /** Saves a sign-in (or sign-out) and hands it to the virtual channels. */
  void apply_jellyfin_auth(JellyfinAuth auth);
  void apply_navidrome_auth(NavidromeAuth auth);
  /** The HDHomeRun tab's Add/Save: adds channels and saves the guide consent. */
  bool add_hdhr_channels(const std::vector<HdhrChannel>& selected,
                         const std::optional<std::string>& device_base, bool share);
  /** Saves whether `device_base` may share its ID for the online TV guide. */
  void set_guide_consent(const std::string& device_base, bool agreed);
  /** Queues a save of the settings as they are now. */
  void save_settings();
  void report_save_failure(const std::string& what, const std::string& message);
  void on_video_realize();
  void reload_list(const std::optional<std::string>& select_id = std::nullopt);
  std::optional<Channel> selected_channel() const;
  /** Asks the user to sign in to `kind`'s server if needed; true once signed in. */
  bool ensure_signed_in(Provider kind);
  void edit_virtual_channel(const Channel& channel);
  /** The channels that are not virtual (for the HDHomeRun guide and signal). */
  static std::vector<Channel> stream_channels(const std::vector<Channel>& channels);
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
  // Start-up reads (settings, channel list, sign-ins) are timed from here:
  // they stay on the UI thread because the first frame needs them.
  const std::chrono::steady_clock::time_point created_ = std::chrono::steady_clock::now();
  MainWindow& window_;
  ConnectionHooks hooks_;
  AppSettings settings_;
  ChannelStore store_;
  MpvPlayer player_;
  std::optional<Channel> current_;
  JellyfinAuth jellyfin_auth_;
  NavidromeAuth navidrome_auth_;
  bool ui_fullscreen_ = false;
  bool player_ready_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();
  // Saves the channel list, settings and sign-ins off the UI thread; a failed
  // save is shown once the UI thread is back (see report_save_failure).
  OrderedWriter writer_{life_, [this](const std::string& what, const std::string& message) {
                          report_save_failure(what, message);
                        }};
  // Last member: destroyed first, while the views it updates still exist.
  std::unique_ptr<GuideController> guide_;
  std::unique_ptr<SignalController> signal_;
  std::unique_ptr<VirtualController> virtual_;
  // Declared last: destroyed first, while the controllers it reads still exist.
  std::unique_ptr<GuideGridWindow> guide_window_;
};

}  // namespace tv
