#pragma once

#include <functional>
#include <optional>
#include <string>

#include <gtkmm.h>

namespace tv {

class PlaybackBar : public Gtk::Box {
 public:
  using Action = std::function<void()>;
  using ToggleAction = std::function<void(bool)>;

  PlaybackBar(Action on_prev, Action on_next, Action on_volume_down,
              Action on_volume_up, ToggleAction on_mute, ToggleAction on_osc,
              Action on_fullscreen, bool osc_enabled);

  /** The playing channel (nullopt: nothing), shown in the info icon's tooltip. */
  void set_now_playing(const std::optional<std::string>& name);
  /** Current show for the playing channel; added to the info icon's tooltip. */
  void set_now_show(const std::string& details);
  void set_volume(int volume, bool muted);
  void set_muted(bool muted);
  void set_osc_active(bool enabled);
  /** The red LIVE badge for virtual channels (no pause or seeking). */
  void set_live(bool live);

 private:
  void on_mute_toggled();
  void update_info();

  ToggleAction on_mute_;
  Gtk::ToggleButton mute_btn_;
  Gtk::ToggleButton osc_btn_;
  Gtk::Image info_icon_;
  std::optional<std::string> playing_name_;
  std::string playing_details_;
  Glib::ustring info_markup_;
  Gtk::Label live_badge_;
  Gtk::Button* vol_down_btn_ = nullptr;
  Gtk::Button* vol_up_btn_ = nullptr;
  sigc::connection mute_conn_;
  sigc::connection osc_conn_;
};

}  // namespace tv
