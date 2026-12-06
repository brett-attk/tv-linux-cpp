#include "view/channel_list.hpp"

#include "view/glyphs.hpp"

#include <algorithm>
#include <cmath>

namespace tv {
namespace {
constexpr const char* kPlayIcon = "media-playback-start-symbolic";
constexpr const char* kStopIcon = "media-playback-stop-symbolic";
constexpr const char* kFavoriteIcon = "emblem-favorite-symbolic";
constexpr int kBtnSize = 28;
constexpr int kHeartSize = 16;
constexpr double kDotDiameter = 6.75;  // drawn size
constexpr int kDotBox = 7;              // widget size (whole pixels)
// The leftmost column: a signal dot, or the TV icon on virtual channels. Wide
// enough for the icon; dots are centred in it, so both have equal space on
// their left and right, and channel names line up on every row.
constexpr int kMarkColumn = 15;
// The row's left margin; the same gap is kept to the right of the dot.
constexpr int kRowMarginStart = 8;
constexpr int kRowSpacing = 4;
// Divider between channels: the theme's text colour, barely visible. (The
// theme's own separator is black at 10% alpha in Yaru-dark: invisible.)
constexpr double kDividerAlpha = 0.12;

/** 1px line in the text colour at kDividerAlpha; follows light/dark themes. */
class Divider : public Gtk::DrawingArea {
 public:
  Divider() {
    set_size_request(-1, 1);
    set_hexpand(true);
  }

 protected:
  bool on_draw(const Cairo::RefPtr<Cairo::Context>& cr) override {
    auto ctx = get_style_context();
    const Gdk::RGBA fg = ctx->get_color(ctx->get_state());
    cr->set_source_rgba(fg.get_red(), fg.get_green(), fg.get_blue(),
                        fg.get_alpha() * kDividerAlpha);
    cr->rectangle(0, 0, get_allocated_width(), get_allocated_height());
    cr->fill();
    return true;
  }
};

/**
 * Group title row ("Virtual", "Over the Air"): small bold dimmed text on a
 * faint band, with hairlines above (except at the top) and below.
 */
class SectionHeader : public Gtk::Label {
 public:
  static constexpr double kBandTint = 0.05;

  SectionHeader(const std::string& title, bool first) : title_(title), first_(first) {
    set_markup("<small><b>" + Glib::Markup::escape_text(title) + "</b></small>");
    set_xalign(0.0f);
    set_margin_start(0);
    set_hexpand(true);
    get_style_context()->add_class("dim-label");
    set_padding(kRowMarginStart + 2, 4);
  }
  const std::string& title() const { return title_; }
  bool first() const { return first_; }

 protected:
  bool on_draw(const Cairo::RefPtr<Cairo::Context>& cr) override {
    auto ctx = get_style_context();
    const Gdk::RGBA fg = ctx->get_color(ctx->get_state());
    const double w = get_allocated_width(), h = get_allocated_height();
    auto fill = [&](double alpha, double y, double height) {
      cr->set_source_rgba(fg.get_red(), fg.get_green(), fg.get_blue(), alpha);
      cr->rectangle(0, y, w, height);
      cr->fill();
    };
    // The label is dimmed (dim-label), so its colour already carries that
    // alpha; these use fixed alphas of the plain colour instead.
    fill(kBandTint, 0, h);
    if (!first_) {
      fill(kDividerAlpha, 0, 1);
    }
    fill(kDividerAlpha, h - 1, 1);
    return Gtk::Label::on_draw(cr);
  }

 private:
  std::string title_;
  bool first_;
};

constexpr double kScanSignalOpacity = 0.8;

/**
 * The mark of a scheduled channel, drawn in the text colour so it follows
 * light and dark themes: a small TV set with rabbit-ear antennas (video,
 * Jellyfin) or headphones (music, Navidrome).
 */
class VirtualIcon : public Gtk::DrawingArea {
 public:
  explicit VirtualIcon(bool music) : music_(music) {
    set_size_request(kMarkColumn, kMarkColumn);
    // Same spacing as SignalDot: equal gaps left and right of the column.
    set_margin_end(kRowMarginStart - kRowSpacing);
    set_valign(Gtk::ALIGN_CENTER);
    set_tooltip_text(music ? "Music channel (Navidrome)" : "Virtual channel (Jellyfin)");
  }

 protected:
  bool on_draw(const Cairo::RefPtr<Cairo::Context>& cr) override {
    auto ctx = get_style_context();
    const Gdk::RGBA fg = ctx->get_color(ctx->get_state());
    cr->set_source_rgba(fg.get_red(), fg.get_green(), fg.get_blue(), fg.get_alpha() * 0.8);
    const double w = get_allocated_width();
    const double h = get_allocated_height();
    if (music_) {
      draw_headphones_glyph(cr, (w - 15.0) / 2.0, (h - 15.0) / 2.0);
    } else {
      draw_tv_glyph(cr, (w - 15.0) / 2.0, (h - 15.0) / 2.0);
    }
    return true;
  }

 private:
  bool music_;
};

/**
 * The theme pads list rows (Yaru: 2px), which would add to the space left of
 * the signal dot. Shrink the row content's left margin by that padding so the
 * dot has exactly kRowMarginStart on both sides. Re-run on theme changes.
 */
void balance_left_gap(Gtk::ListBoxRow* row) {
  auto* child = row->get_child();
  if (!child) {
    return;
  }
  auto ctx = row->get_style_context();
  const auto state = ctx->get_state();
  const int theme_left =
      ctx->get_padding(state).get_left() + ctx->get_border(state).get_left();
  const int margin = std::max(0, kRowMarginStart - theme_left);
  if (child->get_margin_start() != margin) {
    child->set_margin_start(margin);
  }
}

/** Small filled circle in the signal colour; draws nothing without one. */
class SignalDot : public Gtk::DrawingArea {
 public:
  SignalDot() {
    set_size_request(kMarkColumn, kDotBox);
    // Row spacing plus this margin equals the row's left margin.
    set_margin_end(kRowMarginStart - kRowSpacing);
    set_valign(Gtk::ALIGN_CENTER);
    set_halign(Gtk::ALIGN_CENTER);
  }

  void set_state(std::optional<tv::SignalColor> color, bool live) {
    if (color == color_ && live == live_) {
      return;
    }
    color_ = color;
    live_ = live;
    queue_draw();
  }

 protected:
  bool on_draw(const Cairo::RefPtr<Cairo::Context>& cr) override {
    if (!color_) {
      return true;
    }
    double r = 0.0, g = 0.0, b = 0.0;
    switch (*color_) {
      case tv::SignalColor::Good:  // #2ec27e
        r = 0x2e / 255.0, g = 0xc2 / 255.0, b = 0x7e / 255.0;
        break;
      case tv::SignalColor::Mid:  // #e5a50a
        r = 0xe5 / 255.0, g = 0xa5 / 255.0, b = 0x0a / 255.0;
        break;
      case tv::SignalColor::Bad:  // #e01b24
        r = 0xe0 / 255.0, g = 0x1b / 255.0, b = 0x24 / 255.0;
        break;
    }
    const double w = get_allocated_width();
    const double h = get_allocated_height();
    cr->arc(w / 2.0, h / 2.0, kDotDiameter / 2.0, 0.0, 2.0 * M_PI);
    cr->set_source_rgba(r, g, b, live_ ? 1.0 : kScanSignalOpacity);
    cr->fill();
    return true;
  }

 private:
  std::optional<tv::SignalColor> color_;
  bool live_ = false;
};
}  // namespace

ChannelListPane::ChannelListPane(PlayHandler on_play, StopHandler on_stop,
                                 ActionHandler on_edit, ActionHandler on_remove,
                                 ActionHandler on_toggle_favorite)
    : Gtk::Box(Gtk::ORIENTATION_VERTICAL, 6),
      on_play_(std::move(on_play)),
      on_stop_(std::move(on_stop)),
      on_edit_(std::move(on_edit)),
      on_remove_(std::move(on_remove)),
      on_toggle_favorite_(std::move(on_toggle_favorite)) {
  set_size_request(280, -1);
  set_hexpand(false);
  set_hexpand_set(true);
  set_margin_top(8);
  set_margin_bottom(8);
  set_margin_start(8);
  set_margin_end(4);

  auto* heading = Gtk::manage(new Gtk::Label("Channels", Gtk::ALIGN_START));
  heading->get_style_context()->add_class("title");
  pack_start(*heading, Gtk::PACK_SHRINK);

  auto* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
  scrolled->set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
  scrolled->set_propagate_natural_width(false);
  scrolled->set_vexpand(true);
  scrolled->set_hexpand(true);
  scrolled->set_shadow_type(Gtk::SHADOW_IN);

  list_box_.set_selection_mode(Gtk::SELECTION_SINGLE);
  // A title row at the start of each group (the store lists virtual, then
  // music, then the other channels), and a faint 1px line between the
  // other rows.
  list_box_.set_header_func([this](Gtk::ListBoxRow* row, Gtk::ListBoxRow* before) {
    auto group_of = [this](Gtk::ListBoxRow* r) {
      const auto it = rows_.find(r);
      if (it == rows_.end() || !it->second.virtual_channel) {
        return 2;
      }
      return it->second.music ? 1 : 0;
    };
    const bool starts_group = !before || group_of(before) != group_of(row);
    if (starts_group) {
      static const char* const kTitles[] = {"Virtual", "Music", "Over the Air"};
      const std::string title = kTitles[group_of(row)];
      const bool first = before == nullptr;
      if (auto* current = dynamic_cast<SectionHeader*>(row->get_header());
          current && current->title() == title && current->first() == first) {
        return;
      }
      auto* header = Gtk::manage(new SectionHeader(title, first));
      header->show();
      row->set_header(*header);
      return;
    }
    if (dynamic_cast<Divider*>(row->get_header())) {
      return;
    }
    auto* divider = Gtk::manage(new Divider());
    divider->show();
    row->set_header(*divider);
  });
  list_box_.signal_row_selected().connect(
      [this](Gtk::ListBoxRow*) { update_play_buttons(); });
  list_box_.add_events(Gdk::BUTTON_PRESS_MASK);
  list_box_.signal_button_press_event().connect(
      sigc::mem_fun(*this, &ChannelListPane::on_button_press), false);
  scrolled->add(list_box_);
  pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);
}

bool ChannelListPane::on_button_press(GdkEventButton* event) {
  if (!event || event->button != 3) {
    return false;
  }
  auto* row = list_box_.get_row_at_y(static_cast<int>(event->y));
  if (!row || rows_.find(row) == rows_.end()) {
    return false;
  }
  list_box_.select_row(*row);
  popup_channel_menu();
  return true;
}

void ChannelListPane::reload(const std::vector<Channel>& channels,
                             const std::optional<std::string>& select_id,
                             const std::optional<std::string>& playing_id) {
  playing_id_ = playing_id;
  for (auto* child : list_box_.get_children()) {
    list_box_.remove(*child);
  }
  rows_.clear();

  Gtk::ListBoxRow* selected = nullptr;
  for (const auto& channel : channels) {
    auto* row = make_row(channel);
    list_box_.append(*row);
    balance_left_gap(row);  // needs the row inside the list for theme rules
    row->signal_style_updated().connect([row] { balance_left_gap(row); });
    if (select_id && channel.id == *select_id) {
      selected = row;
    } else if (playing_id && channel.id == *playing_id && !selected) {
      selected = row;
    }
  }
  list_box_.invalidate_headers();  // group titles depend on both neighbours
  list_box_.show_all();
  if (selected) {
    list_box_.select_row(*selected);
  }
  update_play_buttons();
}

void ChannelListPane::set_playing(const std::optional<std::string>& channel_id) {
  playing_id_ = channel_id;
  update_play_buttons();
}

void ChannelListPane::select(const std::string& channel_id) {
  for (auto& [row, meta] : rows_) {
    if (meta.channel_id == channel_id) {
      list_box_.select_row(*row);
      return;
    }
  }
}

std::optional<std::string> ChannelListPane::selected_id() const {
  auto* row = list_box_.get_selected_row();
  if (!row) {
    return std::nullopt;
  }
  auto it = rows_.find(const_cast<Gtk::ListBoxRow*>(row));
  if (it == rows_.end()) {
    return std::nullopt;
  }
  return it->second.channel_id;
}

Gtk::ListBoxRow* ChannelListPane::make_row(const Channel& channel) {
  auto* row = Gtk::manage(new Gtk::ListBoxRow());
  auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, kRowSpacing));
  box->set_margin_start(kRowMarginStart);
  box->set_margin_end(4);
  box->set_margin_top(4);
  box->set_margin_bottom(4);

  // Leftmost column, so marks line up: the TV icon for virtual channels,
  // headphones for music channels, otherwise the signal dot (its space is
  // always reserved).
  SignalDot* signal = nullptr;
  if (is_virtual(channel)) {
    box->pack_start(*Gtk::manage(new VirtualIcon(is_music(channel))), Gtk::PACK_SHRINK);
  } else {
    signal = Gtk::manage(new SignalDot());
    box->pack_start(*signal, Gtk::PACK_SHRINK);
  }

  if (channel.favorite) {
    auto* heart = Gtk::manage(
        new Gtk::Image(Glib::ustring(kFavoriteIcon), Gtk::ICON_SIZE_MENU));
    heart->set_pixel_size(kHeartSize);
    heart->set_valign(Gtk::ALIGN_CENTER);
    box->pack_start(*heart, Gtk::PACK_SHRINK);
  }

  // Name with the guide line underneath. The guide line always takes up its
  // space (blank when there is no data) so rows never change height.
  auto* text = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 0));
  text->set_hexpand(true);
  text->set_valign(Gtk::ALIGN_CENTER);
  auto* label = Gtk::manage(new Gtk::Label(channel.name, Gtk::ALIGN_START));
  label->set_ellipsize(Pango::ELLIPSIZE_END);
  auto* guide = Gtk::manage(new Gtk::Label(" ", Gtk::ALIGN_START));
  guide->set_ellipsize(Pango::ELLIPSIZE_END);
  guide->set_single_line_mode(true);
  guide->get_style_context()->add_class("dim-label");
  Pango::AttrList attrs;
  auto scale = Pango::Attribute::create_attr_scale(0.85);
  attrs.insert(scale);
  guide->set_attributes(attrs);
  text->pack_start(*label, Gtk::PACK_SHRINK);
  text->pack_start(*guide, Gtk::PACK_SHRINK);
  box->pack_start(*text, Gtk::PACK_EXPAND_WIDGET);

  auto* slot = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL));
  slot->set_size_request(kBtnSize, kBtnSize);
  slot->set_valign(Gtk::ALIGN_CENTER);

  auto* play_btn = Gtk::manage(new Gtk::Button());
  play_btn->set_relief(Gtk::RELIEF_NONE);
  play_btn->set_can_focus(false);
  play_btn->set_size_request(kBtnSize, kBtnSize);
  auto* image =
      Gtk::manage(new Gtk::Image(Glib::ustring(kPlayIcon), Gtk::ICON_SIZE_BUTTON));
  image->set_pixel_size(16);
  play_btn->set_image(*image);
  play_btn->set_always_show_image(true);
  play_btn->set_opacity(0.0);
  play_btn->set_sensitive(false);
  const std::string channel_id = channel.id;
  play_btn->signal_clicked().connect(
      [this, channel_id] { on_play_clicked(channel_id); });
  slot->pack_start(*play_btn, Gtk::PACK_EXPAND_WIDGET);
  box->pack_end(*slot, Gtk::PACK_SHRINK);

  row->add(*box);
  rows_[row] = RowMeta{channel.id, channel.favorite, is_virtual(channel), is_music(channel),
                       play_btn, image, guide, signal};
  return row;
}

void ChannelListPane::set_guide_info(const std::string& channel_id,
                                     const std::string& line,
                                     const std::string& tooltip) {
  for (auto& [row, meta] : rows_) {
    if (meta.channel_id != channel_id || !meta.guide_label) {
      continue;
    }
    const Glib::ustring text = line.empty() ? " " : line;
    if (meta.guide_label->get_text() != text) {
      meta.guide_label->set_text(text);
    }
    if (row->get_tooltip_text() != tooltip) {
      row->set_tooltip_text(tooltip);
    }
    return;
  }
}

void ChannelListPane::set_signal(const std::string& channel_id,
                                 std::optional<SignalColor> color,
                                 const std::string& tooltip, bool live) {
  for (auto& [row, meta] : rows_) {
    if (meta.channel_id != channel_id || !meta.signal_dot) {
      continue;
    }
    static_cast<SignalDot*>(meta.signal_dot)->set_state(color, live);
    if (meta.signal_dot->get_tooltip_text() != tooltip) {
      meta.signal_dot->set_tooltip_text(tooltip);
    }
    return;
  }
}

void ChannelListPane::popup_channel_menu() {
  // Replace any previous menu so we never leak Gtk::Menu instances.
  context_menu_ = std::make_unique<Gtk::Menu>();
  auto* row = list_box_.get_selected_row();
  bool favorite = false;
  bool virtual_channel = false;
  if (row) {
    auto it = rows_.find(row);
    if (it != rows_.end()) {
      favorite = it->second.favorite;
      virtual_channel = it->second.virtual_channel;
    }
  }

  auto* fav_item = Gtk::manage(new Gtk::MenuItem(
      favorite ? "Remove from favorites" : "Favorite this channel"));
  fav_item->signal_activate().connect([this] {
    if (on_toggle_favorite_) {
      on_toggle_favorite_();
    }
  });
  context_menu_->append(*fav_item);

  auto* edit_item = Gtk::manage(new Gtk::MenuItem(virtual_channel ? "Edit…" : "Edit"));
  edit_item->signal_activate().connect([this] {
    if (on_edit_) {
      on_edit_();
    }
  });
  context_menu_->append(*edit_item);

  if (virtual_channel && on_rebuild_) {
    auto* rebuild_item = Gtk::manage(new Gtk::MenuItem("Rebuild Schedule"));
    rebuild_item->set_tooltip_text(
        "Check Jellyfin for new or removed items and plan everything after the "
        "current program again");
    rebuild_item->signal_activate().connect([this] {
      if (on_rebuild_) {
        on_rebuild_();
      }
    });
    context_menu_->append(*rebuild_item);
  }

  auto* remove_item = Gtk::manage(new Gtk::MenuItem("Remove"));
  remove_item->signal_activate().connect([this] {
    if (on_remove_) {
      on_remove_();
    }
  });
  context_menu_->append(*remove_item);

  context_menu_->show_all();
  context_menu_->popup_at_pointer(nullptr);
}

void ChannelListPane::on_play_clicked(const std::string& channel_id) {
  if (playing_id_ && *playing_id_ == channel_id) {
    if (on_stop_) {
      on_stop_();
    }
  } else if (on_play_) {
    on_play_(channel_id);
  }
}

void ChannelListPane::update_play_buttons() {
  auto* selected = list_box_.get_selected_row();
  for (auto& [row, meta] : rows_) {
    if (row == selected) {
      const bool is_playing = playing_id_ && *playing_id_ == meta.channel_id;
      meta.play_image->set_from_icon_name(is_playing ? kStopIcon : kPlayIcon,
                                          Gtk::ICON_SIZE_BUTTON);
      meta.play_image->set_pixel_size(16);
      meta.play_btn->set_tooltip_text(is_playing ? "Stop" : "Play");
      meta.play_btn->set_opacity(1.0);
      meta.play_btn->set_sensitive(true);
    } else {
      meta.play_btn->set_opacity(0.0);
      meta.play_btn->set_sensitive(false);
    }
  }
}

}  // namespace tv
