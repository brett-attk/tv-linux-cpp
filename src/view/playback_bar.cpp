#include "view/playback_bar.hpp"

#include <string>

namespace tv {

PlaybackBar::PlaybackBar(Action on_prev, Action on_next, Action on_volume_down,
                         Action on_volume_up, ToggleAction on_mute,
                         ToggleAction on_osc, Action on_fullscreen,
                         bool osc_enabled)
    : Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6),
      on_mute_(std::move(on_mute)),
      mute_btn_("Mute"),
      osc_btn_("OSC") {
  set_margin_top(6);
  set_margin_bottom(8);
  set_margin_start(8);
  set_margin_end(8);

  auto* prev_btn = Gtk::manage(new Gtk::Button("◀ Prev"));
  auto* next_btn = Gtk::manage(new Gtk::Button("Next ▶"));
  auto* vol_down_btn = vol_down_btn_ = Gtk::manage(new Gtk::Button("Vol −"));
  auto* vol_up_btn = vol_up_btn_ = Gtk::manage(new Gtk::Button("Vol +"));
  auto* fs_btn = Gtk::manage(new Gtk::Button("Fullscreen"));
  fs_btn->set_size_request(120, -1);

  osc_btn_.set_tooltip_text("Show on-screen controls on the video");
  osc_btn_.set_active(osc_enabled);

  prev_btn->signal_clicked().connect(std::move(on_prev));
  next_btn->signal_clicked().connect(std::move(on_next));
  vol_down_btn->signal_clicked().connect(std::move(on_volume_down));
  vol_up_btn->signal_clicked().connect(std::move(on_volume_up));
  mute_conn_ = mute_btn_.signal_toggled().connect(
      sigc::mem_fun(*this, &PlaybackBar::on_mute_toggled));
  osc_conn_ = osc_btn_.signal_toggled().connect([this, on_osc] {
    if (on_osc) {
      on_osc(osc_btn_.get_active());
    }
  });
  fs_btn->signal_clicked().connect(std::move(on_fullscreen));

  pack_start(*prev_btn, Gtk::PACK_SHRINK);
  pack_start(*next_btn, Gtk::PACK_SHRINK);
  pack_start(*vol_down_btn, Gtk::PACK_SHRINK);
  pack_start(*vol_up_btn, Gtk::PACK_SHRINK);
  pack_start(mute_btn_, Gtk::PACK_SHRINK);
  pack_start(osc_btn_, Gtk::PACK_SHRINK);
  pack_start(*fs_btn, Gtk::PACK_SHRINK);

  // What's playing: an info icon whose tooltip has the channel and show
  // details (a label here was too narrow and cut them off).
  info_icon_.set_from_icon_name("dialog-information-symbolic", Gtk::ICON_SIZE_BUTTON);
  info_icon_.set_valign(Gtk::ALIGN_CENTER);
  info_icon_.set_margin_start(2);
  info_icon_.set_margin_end(4);
  pack_end(info_icon_, Gtk::PACK_SHRINK);
  update_info();

  live_badge_.set_markup("<b>LIVE</b>");
  live_badge_.set_tooltip_text(
      "Virtual channel: it plays on a schedule, like broadcast TV. "
      "Pausing and seeking are not available.");
  live_badge_.set_valign(Gtk::ALIGN_CENTER);
  auto css = Gtk::CssProvider::create();
  css->load_from_data(
      "label { background-color: #c01c28; color: #ffffff; border-radius: 4px;"
      " padding: 1px 6px; font-size: 0.8em; }");
  live_badge_.get_style_context()->add_provider(css, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  live_badge_.set_no_show_all(true);
  pack_end(live_badge_, Gtk::PACK_SHRINK);
}

void PlaybackBar::set_now_playing(const std::optional<std::string>& name) {
  playing_name_ = name && !name->empty() ? name : std::nullopt;
  playing_details_.clear();
  update_info();
}

void PlaybackBar::set_now_show(const std::string& details) {
  if (details != playing_details_) {
    playing_details_ = details;
    update_info();
  }
}

void PlaybackBar::update_info() {
  Glib::ustring markup;
  if (!playing_name_) {
    markup = "Nothing playing";
  } else {
    markup = "<b>Now Playing:</b> " + Glib::Markup::escape_text(*playing_name_);
    if (!playing_details_.empty()) {
      markup += "\n\n" + Glib::Markup::escape_text(playing_details_);
    }
  }
  info_icon_.set_sensitive(playing_name_.has_value());  // dimmed when idle
  if (markup != info_markup_) {
    info_markup_ = markup;
    info_icon_.set_tooltip_markup(markup);  // re-set only on change: keeps an open tooltip steady
  }
}

void PlaybackBar::set_volume(int volume, bool muted) {
  // No level in the bar; the Vol buttons' tooltips give it.
  const auto tip = "Volume " + std::to_string(volume) + "%" + (muted ? " (muted)" : "");
  vol_down_btn_->set_tooltip_text(tip);
  vol_up_btn_->set_tooltip_text(tip);
}

void PlaybackBar::set_muted(bool muted) {
  mute_conn_.block();
  mute_btn_.set_active(muted);
  mute_conn_.unblock();
}

void PlaybackBar::set_osc_active(bool enabled) {
  osc_conn_.block();
  osc_btn_.set_active(enabled);
  osc_conn_.unblock();
}

void PlaybackBar::set_live(bool live) {
  live_badge_.set_visible(live);
  osc_btn_.set_sensitive(!live);
  osc_btn_.set_tooltip_text(live ? "On-screen controls are off for live channels"
                                 : "Show on-screen controls on the video");
}

void PlaybackBar::on_mute_toggled() {
  if (on_mute_) {
    on_mute_(mute_btn_.get_active());
  }
}

}  // namespace tv
