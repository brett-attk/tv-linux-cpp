#include "presenter/main_presenter.hpp"

#include "infra/log.hpp"
#include "infra/perf.hpp"
#include "model/persist.hpp"
#include "view/channel_list.hpp"
#include "view/dialogs.hpp"
#include "view/guide_grid.hpp"
#include "view/connections_dialog.hpp"
#include "view/virtual_wizard.hpp"
#include "view/main_window.hpp"
#include "view/playback_bar.hpp"

#include <algorithm>
#include <stdexcept>

#include <gdk/gdkx.h>

namespace tv {

MainPresenter::MainPresenter(MainWindow& window, ConnectionHooks hooks)
    // A finer heartbeat while measuring, so hitches of a few frames show.
    : watchdog_(std::chrono::milliseconds(750),
                std::chrono::milliseconds(perf::enabled() ? 10 : 100)),
      window_(window),
      hooks_(std::move(hooks)),
      settings_(AppSettings::load()),
      store_(),
      player_(settings_.osc_enabled) {
  // mpv's event thread reports fullscreen changes; act on them on the UI thread.
  player_.set_fullscreen_handler([this, life = life_](bool enabled) {
    bg::post(life, [this, enabled] {
      if (enabled != ui_fullscreen_) {
        set_ui_fullscreen(enabled);
      }
    });
  });
  // Channel list changes are saved on a background writer, newest first.
  store_.set_save_hook([this](const fs::path& path, std::string text) {
    writer_.write("channels", "the channel list", [path, text = std::move(text)] {
      write_file_atomic(path, text, false);
    });
  });

  window_.controls().set_osc_active(settings_.osc_enabled);
  window_.channels().reload(store_.list());
  window_.channels().set_rebuild_handler([this] { rebuild_schedule(); });
  // Controllers only ever call back on the UI thread.
  make_guide();
  make_signal();
  make_virtual();
  jellyfin_auth_ = load_jellyfin_auth();
  navidrome_auth_ = load_navidrome_auth();
  TV_LOG_DEBUG(log::kPresenter, "Read settings, {} channel(s) and sign-ins in {} ms",
               store_.list().size(),
               static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now() - created_)
                                          .count()));
  virtual_->set_provider(std::make_shared<JellyfinProvider>(jellyfin_auth_));
  virtual_->set_provider(std::make_shared<NavidromeProvider>(navidrome_auth_));
  virtual_->set_channels(store_.list());
  // mpv reports on its own thread; hand events to the tuner on the UI thread.
  player_.set_media_handler([life = life_, this](const MediaEvent& event) {
    bg::post(life, [this, event] {
      if (virtual_) {
        virtual_->on_media_event(event);
      }
    });
  });

  window_.video_area().signal_realize().connect(
      sigc::mem_fun(*this, &MainPresenter::on_video_realize));
  window_.signal_key_press_event().connect(
      sigc::mem_fun(*this, &MainPresenter::on_key_press), false);
  window_.signal_window_state_event().connect(
      sigc::mem_fun(*this, &MainPresenter::on_window_state));
}

void MainPresenter::make_guide() {
  auto guide_deps = GuideController::default_deps();
  guide_deps.may_share_device = [this](const std::string& device_base) {
    return settings_.guide_consent_for(device_base);
  };
  guide_deps.show_channel = [this](const std::string& id, const std::string& line,
                                   const std::string& tooltip) {
    window_.channels().set_guide_info(id, line, tooltip);
  };
  guide_deps.show_playing = [this](const std::string& details) {
    if (!current_ || !is_virtual(*current_)) {  // virtual channels have their own
      window_.controls().set_now_show(details);
    }
  };
  guide_ = std::make_unique<GuideController>(std::move(guide_deps),
                                             settings_.guide_enabled);
  guide_->set_channels(stream_channels(store_.list()));
}

void MainPresenter::make_signal() {
  auto signal_deps = SignalController::default_deps();
  signal_deps.show = [this](const std::string& id, std::optional<SignalColor> color,
                            const std::string& tooltip, bool live) {
    window_.channels().set_signal(id, color, tooltip, live);
  };
  signal_ = std::make_unique<SignalController>(std::move(signal_deps));
  signal_->set_channels(stream_channels(store_.list()));
}

void MainPresenter::make_virtual() {
  auto virtual_deps = VirtualController::default_deps();
  virtual_deps.show_channel = [this](const std::string& id, const std::string& line,
                                     const std::string& tooltip) {
    window_.channels().set_guide_info(id, line, tooltip);
  };
  virtual_deps.show_playing = [this](const std::string& details) {
    if (current_ && is_virtual(*current_)) {
      window_.controls().set_now_show(details);
    }
  };
  virtual_deps.play = [this](const std::string& url, const PlayOptions& options) {
    return player_.play(url, options);
  };
  virtual_deps.show_card = [this](const std::string& text) { return player_.show_card(text); };
  virtual_deps.show_overlay = [this](std::optional<std::string> text) {
    player_.set_overlay(std::move(text));
  };
  virtual_deps.seek = [this](double seconds) { player_.seek_to(seconds); };
  virtual_deps.query_position = [this](std::function<void(std::optional<double>)> done) {
    player_.query_position(std::move(done));
  };
  virtual_ = std::make_unique<VirtualController>(std::move(virtual_deps));
}

HdhrPanel::Config MainPresenter::hdhr_config() {
  HdhrPanel::Config hdhr;
  for (const auto& c : store_.list()) {
    hdhr.existing_urls.push_back(c.url);
  }
  hdhr.guide_consent = settings_.guide_consent;
  hdhr.on_add = [this](const std::vector<HdhrChannel>& selected,
                       const std::optional<std::string>& device_base, bool share) {
    return add_hdhr_channels(selected, device_base, share);
  };
  hdhr.discover = hooks_.discover_tuners;
  hdhr.fetch_lineup = hooks_.fetch_lineup;
  return hdhr;
}

ServerLoginPanel::Config MainPresenter::jellyfin_config() {
  ServerLoginPanel::Config jellyfin;
  jellyfin.service = "Jellyfin";
  jellyfin.placeholder = "http://192.168.1.40:8096";
  jellyfin.purpose = "Sign in to use your Jellyfin library for virtual channels.";
  jellyfin.state = jellyfin_state();
  jellyfin.discover = hooks_.discover_jellyfin ? hooks_.discover_jellyfin : [] {
    std::vector<ConnectionPanel::Server> out;
    for (const auto& server : discover_jellyfin_servers()) {
      out.push_back({server.label(), server.address, ""});
    }
    return out;
  };
  jellyfin.normalize = [](const std::string& url) { return normalize_jellyfin_url(url); };
  // Written on the panel's worker before it reports success; read on the UI thread.
  auto jf_signed_in = std::make_shared<JellyfinAuth>();
  jellyfin.sign_in = [jf_signed_in, device = jellyfin_auth_.device_id](
                         const std::string& server, const std::string& user,
                         const std::string& password) {
    *jf_signed_in = JellyfinClient::sign_in(server, user, password, device);
  };
  jellyfin.on_signed_in = [this, jf_signed_in] {
    apply_jellyfin_auth(*jf_signed_in);
    return jellyfin_state();
  };
  jellyfin.on_sign_out = [this] {
    const JellyfinAuth old = jellyfin_auth_;
    bg::run("jf-sign-out", [old] { JellyfinClient(old).sign_out(); });
    // Keep the address, name and device id so signing in again is quick.
    JellyfinAuth auth;
    auth.server_url = old.server_url;
    auth.server_name = old.server_name;
    auth.user_name = old.user_name;
    auth.device_id = old.device_id;
    TV_LOG_INFO(log::kPresenter, "Signed out of Jellyfin");
    apply_jellyfin_auth(std::move(auth));
    return jellyfin_state();
  };
  return jellyfin;
}

ServerLoginPanel::Config MainPresenter::navidrome_config() {
  ServerLoginPanel::Config navidrome;
  navidrome.service = "Navidrome";
  navidrome.placeholder = "http://192.168.1.40:4533";
  navidrome.purpose = "Sign in to use your Navidrome library for music channels.";
  navidrome.state = navidrome_state();
  navidrome.discover = hooks_.discover_navidrome ? hooks_.discover_navidrome : [] {
    std::vector<ConnectionPanel::Server> out;
    for (const auto& server : discover_navidrome_servers()) {
      out.push_back({server.label(), server.address, ""});
    }
    return out;
  };
  navidrome.normalize = [](const std::string& url) { return normalize_navidrome_url(url); };
  auto nd_signed_in = std::make_shared<NavidromeAuth>();
  navidrome.sign_in = [nd_signed_in](const std::string& server, const std::string& user,
                                     const std::string& password) {
    *nd_signed_in = NavidromeClient::sign_in(server, user, password);
  };
  navidrome.on_signed_in = [this, nd_signed_in] {
    apply_navidrome_auth(*nd_signed_in);
    return navidrome_state();
  };
  navidrome.on_sign_out = [this] {
    // Subsonic has no sessions to end: forgetting the token is signing out.
    NavidromeAuth auth;
    auth.server_url = navidrome_auth_.server_url;
    auth.server_name = navidrome_auth_.server_name;
    auth.user = navidrome_auth_.user;
    TV_LOG_INFO(log::kPresenter, "Signed out of Navidrome");
    apply_navidrome_auth(std::move(auth));
    return navidrome_state();
  };
  return navidrome;
}

MainPresenter::~MainPresenter() {
  guide_window_.reset();
  life_->end();
  player_.set_media_handler({});
  perf::shutdown();
  player_.shutdown();
}

void MainPresenter::on_video_realize() {
  auto gdk_window = window_.video_area().get_window();
  if (!gdk_window) {
    TV_LOG_ERROR(log::kPresenter, "Video area realized without a GDK window");
    return;
  }
#ifdef GDK_WINDOWING_X11
  if (!GDK_IS_X11_WINDOW(gdk_window->gobj())) {
    TV_LOG_ERROR(log::kPresenter,
                 "Video area is not an X11 window; mpv cannot embed "
                 "(GDK_BACKEND must be x11)");
    bg::after(life_, {}, [this] {
      window_.show_error("Video embedding requires X11 (run via ./run.sh).");
    });
    return;
  }
  const auto wid =
      static_cast<int64_t>(gdk_x11_window_get_xid(gdk_window->gobj()));
#else
  const int64_t wid = 0;
#endif
  if (!wid) {
    TV_LOG_ERROR(log::kPresenter, "Could not get X11 window id for video pane");
    bg::after(life_, {}, [this] {
      window_.show_error("Could not get X11 window id for video pane.");
    });
    return;
  }
  try {
    player_.attach(wid);
  } catch (const std::exception& exc) {
    TV_LOG_ERROR(log::kPresenter, "Failed to attach mpv: {}",
                 log::describe(exc));
    bg::after(life_, {}, [this, msg = std::string(exc.what())] {
      window_.show_error("Failed to embed mpv: " + msg + "\nDetails: " +
                         log::file_path().string());
    });
    return;
  }
  player_ready_ = true;
  TV_LOG_DEBUG(log::kPresenter, "mpv attached to wid={}", wid);
  const auto channels = store_.list();
  if (!channels.empty()) {
    window_.channels().select(channels.front().id);
  }

  // Perf harness: report ready, optionally auto-play a synthetic stream URL.
  perf::on_player_ready(player_, watchdog_);
  if (perf::enabled()) {
    const std::string url = perf::channel_url();
    if (!url.empty()) {
      Channel channel;
      channel.id = "perf";
      channel.name = "Perf";
      channel.url = url;
      play_channel(channel);
    } else if (!channels.empty()) {
      play_channel(channels.front());
    }
  }
}

void MainPresenter::reload_list(const std::optional<std::string>& select_id) {
  std::optional<std::string> playing_id;
  if (current_) {
    playing_id = current_->id;
  }
  // One sorted copy of the list for every consumer.
  const auto channels = store_.list();
  window_.channels().reload(channels, select_id ? select_id : playing_id, playing_id);
  if (guide_ || signal_) {
    const auto streams = stream_channels(channels);
    if (guide_) {
      guide_->set_channels(streams);
    }
    if (signal_) {
      signal_->set_channels(streams);
    }
  }
  if (virtual_) {
    virtual_->set_channels(channels);
  }
  if (guide_window_ && guide_window_->get_visible()) {
    guide_window_->refresh();
  }
}

std::vector<Channel> MainPresenter::stream_channels(const std::vector<Channel>& channels) {
  std::vector<Channel> out;
  for (const auto& channel : channels) {
    if (!is_virtual(channel)) {
      out.push_back(channel);
    }
  }
  return out;
}

std::optional<Channel> MainPresenter::selected_channel() const {
  auto id = window_.channels().selected_id();
  if (!id) {
    return std::nullopt;
  }
  return store_.get(*id);
}

void MainPresenter::play_requested(const std::string& channel_id) {
  if (auto channel = store_.get(channel_id)) {
    play_channel(*channel);
  }
}

std::pair<int, int> MainPresenter::snapshot_window_size() const {
  int w = 0;
  int h = 0;
  window_.get_size(w, h);
  return {w, h};
}

bool MainPresenter::restore_window_size(std::pair<int, int> size) {
  int w = 0;
  int h = 0;
  window_.get_size(w, h);
  if (size.first > 1 && size.second > 1 &&
      (w != size.first || h != size.second)) {
    window_.resize(size.first, size.second);
  }
  return false;
}

void MainPresenter::schedule_size_restore(std::pair<int, int> size,
                                         bool delayed) {
  // Guarded: a restore still queued when the window closes is skipped.
  bg::after(life_, {}, [this, size] { restore_window_size(size); });
  bg::after(life_, std::chrono::milliseconds(100), [this, size] { restore_window_size(size); });
  if (delayed) {
    bg::after(life_, std::chrono::milliseconds(500), [this, size] { restore_window_size(size); });
  }
}

void MainPresenter::play_channel(const Channel& channel) {
  TV_LOG_INFO(log::kPresenter, "Playing channel '{}' ({})", channel.name,
              channel.id);
  TV_LOG_DEBUG(log::kPresenter, "Channel '{}' url={}", channel.name,
               channel.url);
  const auto size = snapshot_window_size();
  const bool virt = is_virtual(channel);
  current_ = channel;
  window_.controls().set_now_playing(channel.name);
  window_.controls().set_now_show("");
  window_.controls().set_live(virt);
  const std::optional<Channel> stream =
      virt ? std::nullopt : std::optional<Channel>(channel);
  if (guide_) {
    guide_->set_playing(stream);
  }
  if (signal_) {
    signal_->set_playing(stream);
  }
  if (virt) {
    if (player_ready_ && virtual_) {
      virtual_->tune(channel);
    }
  } else {
    if (virtual_) {
      virtual_->untune();
    }
    if (player_ready_) {
      player_.play(channel.url);
    }
  }
  window_.channels().select(channel.id);
  window_.channels().set_playing(channel.id);
  if (guide_window_) {
    guide_window_->set_playing(channel.id);
  }
  schedule_size_restore(size, true);
}

void MainPresenter::refresh_channel_data() {
  TV_LOG_INFO(log::kPresenter, "Refreshing guide and signal data on request");
  if (guide_) {
    guide_->refresh_now();
  }
  if (signal_) {
    signal_->refresh_now();
  }
}

void MainPresenter::stop_playback() {
  TV_LOG_INFO(log::kPresenter, "Stopping playback");
  const auto size = snapshot_window_size();
  current_.reset();
  window_.controls().set_now_playing(std::nullopt);
  window_.controls().set_live(false);
  window_.channels().set_playing(std::nullopt);
  if (guide_window_) {
    guide_window_->set_playing(std::nullopt);
  }
  if (virtual_) {
    virtual_->untune();
  }
  if (guide_) {
    guide_->set_playing(std::nullopt);
  }
  if (signal_) {
    signal_->set_playing(std::nullopt);
  }
  if (player_ready_) {
    player_.stop();
  }
  schedule_size_restore(size, false);
}

void MainPresenter::change_channel(int delta) {
  const auto channels = store_.list();
  if (channels.empty()) {
    return;
  }
  std::string current_id;
  if (current_) {
    current_id = current_->id;
  } else if (auto selected = selected_channel()) {
    current_id = selected->id;
  } else {
    current_id = channels.front().id;
  }
  TV_LOG_DEBUG(log::kPresenter, "Change channel by {} from {}", delta,
               current_id);
  if (auto neighbor = store_.neighbor(current_id, delta)) {
    play_channel(*neighbor);
  }
}

void MainPresenter::show_about_dialog() { show_about(window_); }

bool MainPresenter::add_hdhr_channels(const std::vector<HdhrChannel>& selected,
                                      const std::optional<std::string>& device_base,
                                      bool share) {
  if (device_base) {
    set_guide_consent(*device_base, share);
  }
  if (selected.empty()) {
    return true;
  }
  auto [result, err] = try_store_write<std::string>([&] {
    std::string id;
    for (const auto& channel : selected) {
      id = store_.add(channel.display_name(), channel.url).id;
    }
    return id;
  });
  if (err) {
    TV_LOG_ERROR(log::kPresenter, "Failed while importing channels: {}", err->what());
    window_.show_error("Could not save imported channels: " + std::string(err->what()) +
                       "\nDetails: " + log::file_path().string());
    reload_list(std::nullopt);
    return false;
  }
  TV_LOG_INFO(log::kPresenter, "Imported {} HDHomeRun channel(s)", selected.size());
  reload_list(result);
  return true;
}

void MainPresenter::set_guide_consent(const std::string& device_base, bool agreed) {
  const auto it = settings_.guide_consent.find(device_base);
  if (it != settings_.guide_consent.end() && it->second == agreed) {
    return;
  }
  settings_.guide_consent[device_base] = agreed;
  TV_LOG_INFO(log::kPresenter, "Sharing the device ID of {} for the TV guide: {}",
              device_base, agreed ? "allowed" : "not allowed");
  save_settings();
  guide_->consent_changed();
}

void MainPresenter::edit_channel() {
  auto channel = selected_channel();
  if (!channel) {
    return;
  }
  if (is_virtual(*channel)) {
    edit_virtual_channel(*channel);
    return;
  }
  ChannelDialog dialog(window_, "Edit Channel", &*channel);
  while (true) {
    const int response = dialog.run();
    if (response != Gtk::RESPONSE_OK) {
      break;
    }
    auto values = dialog.get_values();
    if (!values) {
      continue;
    }
    const std::string old_url = channel->url;
    const std::string channel_id = channel->id;
    auto [updated, err] = try_store_write<Channel>([&] {
      auto result = store_.update(channel_id, values->first, values->second);
      if (!result) {
        throw std::runtime_error("channel missing");
      }
      return *result;
    });
    if (err) {
      TV_LOG_ERROR(log::kPresenter, "Failed to save channel edits: {}",
                   err->what());
      window_.show_error("Could not save channel: " + std::string(err->what()) +
                         "\nDetails: " + log::file_path().string());
      break;
    }
    if (updated) {
      TV_LOG_INFO(log::kPresenter, "Edited channel '{}' ({}){}", updated->name,
                  updated->id, updated->url != old_url ? ", url changed" : "");
      reload_list(updated->id);
      if (current_ && current_->id == updated->id) {
        if (updated->url != old_url) {
          play_channel(*updated);
        } else {
          current_ = *updated;
          window_.controls().set_now_playing(updated->name);
          window_.channels().set_playing(updated->id);
        }
      }
    }
    break;
  }
  dialog.hide();
}

void MainPresenter::toggle_favorite() {
  auto channel = selected_channel();
  if (!channel) {
    return;
  }
  const std::string channel_id = channel->id;
  const bool favorite = !channel->favorite;
  auto [updated, err] = try_store_write<Channel>([&] {
    auto result = store_.set_favorite(channel_id, favorite);
    if (!result) {
      throw std::runtime_error("channel missing");
    }
    return *result;
  });
  if (err) {
    TV_LOG_ERROR(log::kPresenter, "Failed to save favorite state: {}",
                 err->what());
    window_.show_error("Could not save favorites: " + std::string(err->what()) +
                       "\nDetails: " + log::file_path().string());
    return;
  }
  if (updated) {
    TV_LOG_DEBUG(log::kPresenter, "Channel {} favorite={}", updated->id,
                 updated->favorite);
    reload_list(updated->id);
  }
}

void MainPresenter::remove_channel() {
  auto channel = selected_channel();
  if (!channel || !confirm_remove(window_, channel->name)) {
    return;
  }
  const bool was_playing = current_ && current_->id == channel->id;
  const int index = store_.index_of(channel->id);
  const std::string channel_id = channel->id;
  auto [removed, err] =
      try_store_write<bool>([&] { return store_.remove(channel_id); });
  (void)removed;
  if (err) {
    TV_LOG_ERROR(log::kPresenter, "Failed to remove channel: {}", err->what());
    window_.show_error("Could not remove channel: " + std::string(err->what()) +
                       "\nDetails: " + log::file_path().string());
    return;
  }
  TV_LOG_INFO(log::kPresenter, "Removed channel '{}' ({})", channel->name,
              channel_id);
  if (was_playing) {
    stop_playback();
  }
  if (is_virtual(*channel) && virtual_) {
    virtual_->forget(virtual_id(*channel));
  }
  const auto remaining = store_.list();
  std::optional<std::string> select_id;
  if (!remaining.empty() && index >= 0) {
    const int pick =
        std::min(index, static_cast<int>(remaining.size()) - 1);
    select_id = remaining[static_cast<size_t>(pick)].id;
  }
  reload_list(select_id);
}

void MainPresenter::manage_connections() { open_connections(ConnectionsDialog::Tab::HdHomeRun); }

ServerLoginPanel::State MainPresenter::jellyfin_state() const {
  return {jellyfin_auth_.signed_in(), jellyfin_auth_.server_url, jellyfin_auth_.server_name,
          jellyfin_auth_.user_name};
}

ServerLoginPanel::State MainPresenter::navidrome_state() const {
  return {navidrome_auth_.signed_in(), navidrome_auth_.server_url, navidrome_auth_.server_name,
          navidrome_auth_.user};
}

void MainPresenter::open_connections(ConnectionsDialog::Tab tab, Gtk::Window* parent) {
  static constexpr const char* kTabNames[] = {"HDHomeRun", "Jellyfin", "Navidrome"};
  TV_LOG_INFO(log::kPresenter, "Opened Manage Connections on the {} tab{}",
              kTabNames[static_cast<int>(tab)], parent ? " (from Add Virtual Channel)" : "");
  ConnectionsDialog dialog(parent ? *parent : static_cast<Gtk::Window&>(window_), hdhr_config(),
                           jellyfin_config(), navidrome_config(), tab);
  dialog.run();
  dialog.hide();
  TV_LOG_DEBUG(log::kPresenter, "Closed Manage Connections");
}

void MainPresenter::apply_jellyfin_auth(JellyfinAuth auth) {
  writer_.write("jellyfin", "the Jellyfin sign-in", [auth] { save_jellyfin_auth(auth); });
  jellyfin_auth_ = auth;
  virtual_->set_provider(std::make_shared<JellyfinProvider>(std::move(auth)));
}

void MainPresenter::apply_navidrome_auth(NavidromeAuth auth) {
  writer_.write("navidrome", "the Navidrome sign-in",
                [auth] { save_navidrome_auth(auth); });
  navidrome_auth_ = auth;
  virtual_->set_provider(std::make_shared<NavidromeProvider>(std::move(auth)));
}

bool MainPresenter::ensure_signed_in(Provider kind) {
  auto signed_in = [&] {
    const auto p = virtual_->provider(kind);
    return p && p->signed_in();
  };
  if (!signed_in()) {
    open_connections(kind == Provider::Navidrome ? ConnectionsDialog::Tab::Navidrome
                                                 : ConnectionsDialog::Tab::Jellyfin);
  }
  return signed_in();
}

void MainPresenter::add_virtual_channel() {
  VirtualWizard wizard(
      window_, [this](Provider kind) { return virtual_->provider(kind); },
      [this](Provider kind, Gtk::Window& parent) {
        open_connections(kind == Provider::Navidrome ? ConnectionsDialog::Tab::Navidrome
                                                     : ConnectionsDialog::Tab::Jellyfin,
                         &parent);
      });
  TV_LOG_INFO(log::kPresenter, "Opened Add Virtual Channel");
  const int response = wizard.run();
  wizard.hide();
  if (response != Gtk::RESPONSE_OK) {
    TV_LOG_DEBUG(log::kPresenter, "Add Virtual Channel closed without creating a channel");
    return;
  }
  const auto def = wizard.definition();
  const auto url = def.music() ? music_url(def.vid) : virtual_url(def.vid);
  auto [channel, err] = try_store_write<Channel>([&] { return store_.add(def.name, url); });
  if (err || !channel) {
    TV_LOG_ERROR(log::kPresenter, "Failed to save the new channel: {}",
                 err ? err->what() : "unknown error");
    window_.show_error("Could not save channel: " +
                       std::string(err ? err->what() : "unknown error") +
                       "\nDetails: " + log::file_path().string());
    return;
  }
  virtual_->create(def, wizard.pool());
  reload_list(channel->id);
  play_channel(*channel);
}

void MainPresenter::edit_virtual_channel(const Channel& channel) {
  const auto kind = is_music(channel) ? Provider::Navidrome : Provider::Jellyfin;
  if (!ensure_signed_in(kind)) {
    return;
  }
  const auto vid = virtual_id(channel);
  VirtualChannelDef def;
  if (const auto* existing = virtual_->find(vid)) {
    def = existing->def;
  } else {  // the file went missing: start over under the same id
    def = default_def(kind);
    def.vid = vid;
    def.name = channel.name;
    def.seed = new_virtual_seed();
  }
  VirtualWizard wizard(window_, virtual_->provider(kind), def);
  const int response = wizard.run();
  wizard.hide();
  if (response != Gtk::RESPONSE_OK) {
    return;
  }
  const auto updated_def = wizard.definition();
  auto [updated, err] = try_store_write<Channel>([&] {
    auto result = store_.update(channel.id, updated_def.name, channel.url);
    if (!result) {
      throw std::runtime_error("channel missing");
    }
    return *result;
  });
  if (err || !updated) {
    window_.show_error("Could not save channel: " +
                       std::string(err ? err->what() : "unknown error") +
                       "\nDetails: " + log::file_path().string());
    return;
  }
  virtual_->update(updated_def, wizard.pool());
  reload_list(updated->id);
  if (current_ && current_->id == updated->id) {
    current_ = *updated;
    window_.controls().set_now_playing(updated->name);
  }
}

void MainPresenter::show_guide() {
  if (!guide_window_) {
    guide_window_ = std::make_unique<GuideGridWindow>(
        window_,
        [this](std::int64_t from, std::int64_t to) {
          std::vector<GuideRow> rows;
          for (const auto& channel : store_.list()) {
            GuideRow row;
            row.channel_id = channel.id;
            row.name = channel.name;
            row.favorite = channel.favorite;
            row.virtual_channel = is_virtual(channel);
            row.music = is_music(channel);
            if (row.virtual_channel) {
              row.programs = virtual_->programs(virtual_id(channel), from, to);
            } else if (guide_) {
              row.programs = guide_->programs(channel.url, from, to);
            }
            rows.push_back(std::move(row));
          }
          return rows;
        },
        [this](const std::string& channel_id) { play_requested(channel_id); });
  }
  guide_window_->set_playing(current_ ? std::optional<std::string>(current_->id)
                                      : std::nullopt);
  guide_window_->jump_to_now();
  guide_window_->present();
}

void MainPresenter::rebuild_schedule() {
  auto channel = selected_channel();
  if (channel && is_virtual(*channel) && virtual_) {
    virtual_->rebuild(virtual_id(*channel));
  }
}

void MainPresenter::volume_up() {
  window_.controls().set_volume(player_.volume_up(), player_.muted());
}

void MainPresenter::volume_down() {
  window_.controls().set_volume(player_.volume_down(), player_.muted());
}

void MainPresenter::mute_toggled(bool muted) {
  player_.set_mute(muted);
  window_.controls().set_volume(player_.volume(), player_.muted());
}

void MainPresenter::on_mute_key() {
  const bool muted = player_.mute_toggle();
  window_.controls().set_muted(muted);
  window_.controls().set_volume(player_.volume(), muted);
}

void MainPresenter::osc_toggled(bool enabled) {
  TV_LOG_DEBUG(log::kPresenter, "OSC {}", enabled ? "enabled" : "disabled");
  player_.set_osc_enabled(enabled);
  settings_.osc_enabled = enabled;
  save_settings();
}

void MainPresenter::save_settings() {
  writer_.write("settings", "settings", [settings = settings_] { settings.save(); });
}

void MainPresenter::report_save_failure(const std::string& what, const std::string& message) {
  window_.show_error("Could not save " + what + ": " + message +
                     "\nYour changes are kept while the app runs and saved again with the "
                     "next change.\nDetails: " +
                     log::file_path().string());
}

void MainPresenter::fullscreen_clicked() {
  set_ui_fullscreen(!ui_fullscreen_);
}

void MainPresenter::set_ui_fullscreen(bool enabled) {
  TV_LOG_DEBUG(log::kPresenter, "UI fullscreen={}", enabled);
  ui_fullscreen_ = enabled;
  if (enabled) {
    window_.set_chrome_visible(false);
    window_.fullscreen();
  } else {
    window_.unfullscreen();
    window_.set_chrome_visible(true);
  }
  if (player_ready_) {
    player_.set_fullscreen(enabled);
  }
}

bool MainPresenter::on_window_state(GdkEventWindowState* event) {
  if (!event) {
    return false;
  }
  if (event->changed_mask & GDK_WINDOW_STATE_FULLSCREEN) {
    const bool is_fs =
        (event->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
    if (!is_fs && ui_fullscreen_) {
      ui_fullscreen_ = false;
      window_.set_chrome_visible(true);
      if (player_ready_) {
        player_.set_fullscreen(false);
      }
    }
  }
  return false;
}

bool MainPresenter::on_key_press(GdkEventKey* event) {
  if (!event) {
    return false;
  }
  const auto key = event->keyval;
  if (key == GDK_KEY_Escape && ui_fullscreen_) {
    set_ui_fullscreen(false);
    return true;
  }
  if ((key == GDK_KEY_f || key == GDK_KEY_F) &&
      !(event->state & GDK_CONTROL_MASK)) {
    if (dynamic_cast<Gtk::Entry*>(window_.get_focus())) {
      return false;
    }
    set_ui_fullscreen(!ui_fullscreen_);
    return true;
  }
  if (key == GDK_KEY_plus || key == GDK_KEY_equal || key == GDK_KEY_KP_Add) {
    volume_up();
    return true;
  }
  if (key == GDK_KEY_minus || key == GDK_KEY_KP_Subtract) {
    volume_down();
    return true;
  }
  if (key == GDK_KEY_m || key == GDK_KEY_M) {
    on_mute_key();
    return true;
  }
  if ((key == GDK_KEY_g || key == GDK_KEY_G) &&
      !(event->state & (GDK_CONTROL_MASK | GDK_MOD1_MASK))) {
    if (dynamic_cast<Gtk::Entry*>(window_.get_focus())) {
      return false;
    }
    show_guide();
    return true;
  }
  if (key == GDK_KEY_Page_Up) {
    change_channel(-1);
    return true;
  }
  if (key == GDK_KEY_Page_Down) {
    change_channel(1);
    return true;
  }
  return false;
}

}  // namespace tv
