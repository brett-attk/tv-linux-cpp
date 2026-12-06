#pragma once

#include "model/channel.hpp"
#include "model/hdhr_signal.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

class ChannelListPane : public Gtk::Box {
 public:
  using PlayHandler = std::function<void(const std::string&)>;
  using StopHandler = std::function<void()>;
  using ActionHandler = std::function<void()>;

  ChannelListPane(PlayHandler on_play, StopHandler on_stop, ActionHandler on_edit,
                  ActionHandler on_remove, ActionHandler on_toggle_favorite);

  void reload(const std::vector<Channel>& channels,
              const std::optional<std::string>& select_id = std::nullopt,
              const std::optional<std::string>& playing_id = std::nullopt);
  void set_playing(const std::optional<std::string>& channel_id);
  void select(const std::string& channel_id);
  std::optional<std::string> selected_id() const;
  /** Second line under the channel name ("" clears it) and the row tooltip. */
  void set_guide_info(const std::string& channel_id, const std::string& line,
                      const std::string& tooltip);
  /**
   * Signal dot left of the channel number: green/yellow/red, or nothing for
   * nullopt. Live readings are drawn at full strength, scan levels slightly
   * faded.
   */
  void set_signal(const std::string& channel_id, std::optional<SignalColor> color,
                  const std::string& tooltip, bool live);
  /** Adds "Rebuild Schedule" to the context menu of virtual channels. */
  void set_rebuild_handler(ActionHandler on_rebuild) { on_rebuild_ = std::move(on_rebuild); }

 private:
  struct RowMeta {
    std::string channel_id;
    bool favorite = false;
    bool virtual_channel = false;  // video or music
    bool music = false;
    Gtk::Button* play_btn = nullptr;
    Gtk::Image* play_image = nullptr;
    Gtk::Label* guide_label = nullptr;
    Gtk::DrawingArea* signal_dot = nullptr;  // a SignalDot (channel_list.cpp)
  };

  Gtk::ListBoxRow* make_row(const Channel& channel);
  void popup_channel_menu();
  void update_play_buttons();
  void on_play_clicked(const std::string& channel_id);
  bool on_button_press(GdkEventButton* event);

  PlayHandler on_play_;
  StopHandler on_stop_;
  ActionHandler on_edit_;
  ActionHandler on_remove_;
  ActionHandler on_toggle_favorite_;
  ActionHandler on_rebuild_;
  std::optional<std::string> playing_id_;
  std::map<Gtk::ListBoxRow*, RowMeta> rows_;
  Gtk::ListBox list_box_;
  std::unique_ptr<Gtk::Menu> context_menu_;
};

}  // namespace tv
