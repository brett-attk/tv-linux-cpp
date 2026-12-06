#pragma once

#include <cmath>

#include <cairomm/context.h>

namespace tv {

/**
 * The "virtual channel" mark: a small TV set with rabbit-ear antennas, about
 * 15x15 px, its top-left corner at (x0, y0). Uses the current source colour.
 */
inline void draw_tv_glyph(const Cairo::RefPtr<Cairo::Context>& cr, double x0, double y0) {
  cr->save();
  cr->set_line_width(1.5);
  cr->set_line_cap(Cairo::LINE_CAP_ROUND);
  // Antennas.
  cr->move_to(x0 + 5.0, y0 + 1.0);
  cr->line_to(x0 + 7.5, y0 + 4.5);
  cr->line_to(x0 + 10.5, y0 + 1.0);
  cr->stroke();
  // Screen: a rounded rectangle.
  const double x = x0 + 1.0, y = y0 + 4.75, w = 13.0, h = 9.0, r = 2.0;
  cr->begin_new_sub_path();
  cr->arc(x + w - r, y + r, r, -M_PI / 2.0, 0.0);
  cr->arc(x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
  cr->arc(x + r, y + h - r, r, M_PI / 2.0, M_PI);
  cr->arc(x + r, y + r, r, M_PI, 1.5 * M_PI);
  cr->close_path();
  cr->stroke();
  // The power light.
  cr->arc(x + w - 3.0, y + h - 3.0, 0.9, 0.0, 2.0 * M_PI);
  cr->fill();
  cr->restore();
}

}  // namespace tv
