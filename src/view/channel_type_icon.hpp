#pragma once

#include "view/glyphs.hpp"

#include <cmath>

#include <gtkmm.h>

namespace tv {

/**
 * The mark of a scheduled channel, drawn in the text colour so it follows
 * light and dark themes (and dims with the widget when insensitive): a small
 * TV set with rabbit-ear antennas (video, Jellyfin) or headphones (music,
 * Navidrome). The channel list shows it at scale 1; the Add Virtual Channel
 * wizard shows the same marks larger, so people learn which is which.
 */
class ChannelTypeIcon : public Gtk::DrawingArea {
 public:
  static constexpr double kGlyphSize = 15.0;  // see glyphs.hpp

  explicit ChannelTypeIcon(bool music, double scale = 1.0) : music_(music), scale_(scale) {
    const int size = static_cast<int>(std::lround(kGlyphSize * scale_));
    set_size_request(size, size);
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
    cr->save();
    cr->translate((w - kGlyphSize * scale_) / 2.0, (h - kGlyphSize * scale_) / 2.0);
    cr->scale(scale_, scale_);
    if (music_) {
      draw_headphones_glyph(cr, 0.0, 0.0);
    } else {
      draw_tv_glyph(cr, 0.0, 0.0);
    }
    cr->restore();
    return true;
  }

 private:
  bool music_;
  double scale_;
};

}  // namespace tv
