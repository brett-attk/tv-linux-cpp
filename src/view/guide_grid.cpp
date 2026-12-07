#include "view/guide_grid.hpp"

#include "view/glyphs.hpp"

#include "infra/log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>

namespace tv {
namespace {

constexpr std::int64_t kSpan = 3 * 3600;      // one page
constexpr std::int64_t kStep = 90 * 60;       // Earlier / Later
constexpr std::int64_t kSlot = 30 * 60;       // tick spacing
constexpr std::int64_t kMaxBack = 6 * 3600;   // how far into the past to page
constexpr std::int64_t kMaxAhead = 365 * 24 * 3600;  // virtual channels plan a year
constexpr std::int64_t kDay = 24 * 3600;
constexpr int kColumn = 210;  // channel names
constexpr int kRowHeight = 48;
constexpr int kHeaderHeight = 28;

std::int64_t now_seconds() { return static_cast<std::int64_t>(std::time(nullptr)); }

std::int64_t slot_floor(std::int64_t t) { return t - (((t % kSlot) + kSlot) % kSlot); }

void set_rgba(const Cairo::RefPtr<Cairo::Context>& cr, const Gdk::RGBA& c, double alpha) {
  cr->set_source_rgba(c.get_red(), c.get_green(), c.get_blue(), c.get_alpha() * alpha);
}

void rounded_rect(const Cairo::RefPtr<Cairo::Context>& cr, double x, double y, double w,
                  double h, double r) {
  r = std::min({r, w / 2.0, h / 2.0});
  cr->begin_new_sub_path();
  cr->arc(x + w - r, y + r, r, -M_PI / 2.0, 0.0);
  cr->arc(x + w - r, y + h - r, r, 0.0, M_PI / 2.0);
  cr->arc(x + r, y + h - r, r, M_PI / 2.0, M_PI);
  cr->arc(x + r, y + r, r, M_PI, 1.5 * M_PI);
  cr->close_path();
}

std::string day_label(std::int64_t t) {
  const std::time_t tt = static_cast<std::time_t>(t);
  const std::time_t now = std::time(nullptr);
  std::tm a{}, b{};
  localtime_r(&tt, &a);
  localtime_r(&now, &b);
  char buf[64];
  std::strftime(buf, sizeof(buf), "%a %b %e", &a);
  std::string out = buf;
  if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) {
    out = "Today, " + out;
  } else if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday + 1) {
    out = "Tomorrow, " + out;
  }
  return out;
}

}  // namespace

GuideGridWindow::GuideGridWindow(Gtk::Window& parent, Listings listings, Tune tune)
    : listings_(std::move(listings)),
      tune_(std::move(tune)),
      date_label_("", Gtk::ALIGN_START),
      details_("", Gtk::ALIGN_START) {
  set_title("TV Guide");
  set_transient_for(parent);
  set_default_size(1000, 600);
  set_type_hint(Gdk::WINDOW_TYPE_HINT_NORMAL);

  auto* outer = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 0));
  add(*outer);

  auto* bar = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
  bar->set_margin_top(8);
  bar->set_margin_bottom(8);
  bar->set_margin_start(12);
  bar->set_margin_end(12);
  date_label_.set_hexpand(true);
  bar->pack_start(date_label_, Gtk::PACK_EXPAND_WIDGET);
  earlier_btn_.signal_clicked().connect([this] { page(-kStep); });
  now_btn_.signal_clicked().connect([this] { jump_to_now(); });
  later_btn_.signal_clicked().connect([this] { page(kStep); });
  bar->pack_start(earlier_btn_, Gtk::PACK_SHRINK);
  bar->pack_start(now_btn_, Gtk::PACK_SHRINK);
  bar->pack_start(later_btn_, Gtk::PACK_SHRINK);
  outer->pack_start(*bar, Gtk::PACK_SHRINK);

  header_.set_size_request(-1, kHeaderHeight);
  header_.signal_draw().connect(sigc::mem_fun(*this, &GuideGridWindow::draw_header));
  outer->pack_start(header_, Gtk::PACK_SHRINK);

  canvas_.add_events(Gdk::BUTTON_PRESS_MASK | Gdk::SCROLL_MASK | Gdk::SMOOTH_SCROLL_MASK);
  canvas_.set_can_focus(true);
  canvas_.set_has_tooltip(true);
  canvas_.signal_draw().connect(sigc::mem_fun(*this, &GuideGridWindow::draw_rows));
  canvas_.signal_button_press_event().connect(
      sigc::mem_fun(*this, &GuideGridWindow::on_canvas_press));
  canvas_.signal_scroll_event().connect(sigc::mem_fun(*this, &GuideGridWindow::on_canvas_scroll),
                                        false);
  canvas_.signal_query_tooltip().connect(
      sigc::mem_fun(*this, &GuideGridWindow::on_canvas_tooltip));
  scroller_.set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
  scroller_.add(canvas_);
  scroller_.set_vexpand(true);
  outer->pack_start(scroller_, Gtk::PACK_EXPAND_WIDGET);

  outer->pack_start(*Gtk::manage(new Gtk::Separator()), Gtk::PACK_SHRINK);
  details_.set_margin_top(8);
  details_.set_margin_bottom(10);
  details_.set_margin_start(12);
  details_.set_margin_end(12);
  details_.set_line_wrap(true);
  details_.set_lines(3);
  details_.set_ellipsize(Pango::ELLIPSIZE_END);
  details_.set_xalign(0.0f);
  details_.set_size_request(-1, 64);
  details_.set_valign(Gtk::ALIGN_START);
  outer->pack_start(details_, Gtk::PACK_SHRINK);

  signal_key_press_event().connect(sigc::mem_fun(*this, &GuideGridWindow::on_key), false);
  // Closing only hides; the presenter keeps the window for next time.
  signal_delete_event().connect([this](GdkEventAny*) {
    hide();
    return true;
  });
  tick_ = Glib::signal_timeout().connect_seconds(
      [this] {
        if (get_visible()) {
          refresh();
        }
        return true;
      },
      60);

  start_ = slot_floor(now_seconds());
  show_all_children();
  refresh();
}

GuideGridWindow::~GuideGridWindow() { tick_.disconnect(); }

void GuideGridWindow::refresh() {
  const auto started = std::chrono::steady_clock::now();
  rows_ = listings_ ? listings_(start_, start_ + kSpan) : std::vector<GuideRow>{};
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                      std::chrono::steady_clock::now() - started)
                      .count();
  std::size_t program_count = 0;
  for (const auto& r : rows_) {
    program_count += r.programs.size();
  }
  TV_LOG_DEBUG(log::kUi, "TV Guide: {} channel(s), {} program(s) from {} in {} us", rows_.size(),
               program_count, format_clock(start_), static_cast<long long>(us));
  if (sel_row_ >= static_cast<int>(rows_.size())) {
    sel_row_ = rows_.empty() ? -1 : static_cast<int>(rows_.size()) - 1;
  }
  sel_program_ = -1;
  if (sel_row_ >= 0 && sel_start_ >= 0) {
    const auto& programs = rows_[static_cast<size_t>(sel_row_)].programs;
    for (size_t i = 0; i < programs.size(); ++i) {
      if (programs[i].start == sel_start_) {
        sel_program_ = static_cast<int>(i);
      }
    }
  }
  canvas_.set_size_request(-1, std::max(1, static_cast<int>(rows_.size())) * kRowHeight);
  update_labels();
  header_.queue_draw();
  canvas_.queue_draw();
}

void GuideGridWindow::set_playing(const std::optional<std::string>& channel_id) {
  playing_ = channel_id;
  canvas_.queue_draw();
}

void GuideGridWindow::jump_to_now() {
  start_ = slot_floor(now_seconds());
  sel_start_ = -1;
  refresh();
}

void GuideGridWindow::page(std::int64_t seconds) {
  const auto now = slot_floor(now_seconds());
  start_ = std::clamp(start_ + seconds, now - kMaxBack, now + kMaxAhead);
  refresh();
}

void GuideGridWindow::update_labels() {
  const auto now = now_seconds();
  date_label_.set_markup("<b>" + Glib::Markup::escape_text(day_label(start_)) + "</b>  " +
                         Glib::Markup::escape_text(format_clock(start_) + " \xe2\x80\x93 " +
                                                   format_clock(start_ + kSpan)));
  earlier_btn_.set_sensitive(start_ > slot_floor(now) - kMaxBack);
  later_btn_.set_sensitive(start_ < slot_floor(now) + kMaxAhead);
  std::string text;
  if (sel_row_ >= 0 && sel_row_ < static_cast<int>(rows_.size())) {
    const auto& row = rows_[sel_row_];
    if (sel_program_ >= 0 && sel_program_ < static_cast<int>(row.programs.size())) {
      text = row.name + " \xc2\xb7 " + describe(row.programs[sel_program_]);
    } else {
      text = row.name;
    }
  } else {
    text = rows_.empty() ? "No channels yet. Add some from the Settings menu."
                         : "Click a show that's on now to watch it, or any show for "
                           "details. Arrow keys move, Page Up/Down change the day, Enter tunes.";
  }
  details_.set_text(text);
}

std::string GuideGridWindow::describe(const GuideProgram& p) const {
  std::string text = format_clock(p.start) + " \xe2\x80\x93 " + format_clock(p.end) + "  " +
                     (p.filler ? std::string("Break") : p.title);
  if (!p.episode_title.empty()) {
    text += " \xc2\xb7 " + p.episode_title;
  }
  if (!p.synopsis.empty()) {
    text += "\n" + p.synopsis;
  }
  return text;
}

Gdk::RGBA GuideGridWindow::accent() const {
  Gdk::RGBA color;
  auto ctx = canvas_.get_style_context();
  if (!ctx->lookup_color("theme_selected_bg_color", color)) {
    color.set("#3584e4");
  }
  return color;
}

double GuideGridWindow::x_of(std::int64_t t, double width) const {
  return kColumn + static_cast<double>(t - start_) * (width - kColumn) / kSpan;
}

// ---- drawing -----------------------------------------------------------------------

bool GuideGridWindow::draw_header(const Cairo::RefPtr<Cairo::Context>& cr) {
  auto ctx = header_.get_style_context();
  const Gdk::RGBA fg = ctx->get_color(ctx->get_state());
  const double w = header_.get_allocated_width();
  const double h = header_.get_allocated_height();

  auto layout = header_.create_pango_layout("Channel");
  set_rgba(cr, fg, 0.6);
  int tw = 0, th = 0;
  layout->get_pixel_size(tw, th);
  cr->move_to(12, (h - th) / 2.0);
  layout->show_in_cairo_context(cr);

  for (std::int64_t t = slot_floor(start_); t <= start_ + kSpan; t += kSlot) {
    if (t < start_) {
      continue;
    }
    const double x = std::floor(x_of(t, w)) + 0.5;
    set_rgba(cr, fg, 0.2);
    cr->move_to(x, h * 0.35);
    cr->line_to(x, h);
    cr->set_line_width(1.0);
    cr->stroke();
    auto label = header_.create_pango_layout(format_clock(t));
    label->get_pixel_size(tw, th);
    if (x + 5 + tw < w) {
      set_rgba(cr, fg, 0.8);
      cr->move_to(x + 5, (h - th) / 2.0);
      label->show_in_cairo_context(cr);
    }
  }
  const auto now = now_seconds();
  if (now >= start_ && now < start_ + kSpan) {
    const double x = x_of(now, w);
    cr->set_source_rgb(0.88, 0.11, 0.14);
    cr->move_to(x - 5, h - 6);
    cr->line_to(x + 5, h - 6);
    cr->line_to(x, h);
    cr->close_path();
    cr->fill();
  }
  set_rgba(cr, fg, 0.12);
  cr->rectangle(0, h - 1, w, 1);
  cr->fill();
  return true;
}

bool GuideGridWindow::draw_rows(const Cairo::RefPtr<Cairo::Context>& cr) {
  auto ctx = canvas_.get_style_context();
  const Gdk::RGBA fg = ctx->get_color(ctx->get_state());
  const Gdk::RGBA hi = accent();
  const double w = canvas_.get_allocated_width();
  const auto now = now_seconds();

  // Only draw rows in the exposed area.
  double cx1 = 0, cy1 = 0, cx2 = 0, cy2 = 0;
  cr->get_clip_extents(cx1, cy1, cx2, cy2);
  const int first = std::max(0, static_cast<int>(cy1) / kRowHeight);
  const int last = std::min(static_cast<int>(rows_.size()) - 1,
                            static_cast<int>(cy2) / kRowHeight);

  for (int r = first; r <= last; ++r) {
    const auto& row = rows_[static_cast<size_t>(r)];
    const double y = r * kRowHeight;

    if (playing_ && *playing_ == row.channel_id) {
      set_rgba(cr, hi, 0.12);
      cr->rectangle(0, y, kColumn, kRowHeight);
      cr->fill();
      set_rgba(cr, hi, 1.0);
      cr->rectangle(0, y + 4, 3, kRowHeight - 8);
      cr->fill();
    }

    // Channel column: virtual mark, heart, name.
    double tx = 12;
    if (row.virtual_channel) {
      set_rgba(cr, fg, 0.75);
      if (row.music) {
        draw_headphones_glyph(cr, tx, y + (kRowHeight - 15) / 2.0);
      } else {
        draw_tv_glyph(cr, tx, y + (kRowHeight - 15) / 2.0);
      }
      tx += 21;
    }
    if (row.favorite) {
      auto heart = canvas_.create_pango_layout("\xe2\x99\xa5");
      int hw = 0, hh = 0;
      heart->get_pixel_size(hw, hh);
      cr->set_source_rgb(0.88, 0.11, 0.14);
      cr->move_to(tx, y + (kRowHeight - hh) / 2.0);
      heart->show_in_cairo_context(cr);
      tx += hw + 6;
    }
    auto name = canvas_.create_pango_layout(row.name);
    name->set_width(static_cast<int>((kColumn - tx - 8) * PANGO_SCALE));
    name->set_ellipsize(Pango::ELLIPSIZE_END);
    int nw = 0, nh = 0;
    name->get_pixel_size(nw, nh);
    set_rgba(cr, fg, 1.0);
    cr->move_to(tx, y + (kRowHeight - nh) / 2.0);
    name->show_in_cairo_context(cr);

    // Programs.
    if (row.programs.empty()) {
      auto none = canvas_.create_pango_layout("No guide data");
      int ow = 0, oh = 0;
      none->get_pixel_size(ow, oh);
      set_rgba(cr, fg, 0.35);
      cr->move_to(kColumn + 10, y + (kRowHeight - oh) / 2.0);
      none->show_in_cairo_context(cr);
    }
    for (size_t i = 0; i < row.programs.size(); ++i) {
      const auto& p = row.programs[i];
      const double x0 = std::max<double>(kColumn, x_of(p.start, w));
      const double x1 = std::min(w, x_of(p.end, w));
      if (x1 - x0 < 1.0) {
        continue;
      }
      const double bx = x0 + 1.5, by = y + 4, bw = x1 - x0 - 3, bh = kRowHeight - 8;
      const bool on_now = p.start <= now && now < p.end;
      const bool past = p.end <= now;
      rounded_rect(cr, bx, by, std::max(1.0, bw), bh, 4);
      if (p.filler) {
        set_rgba(cr, fg, 0.03);
        cr->fill_preserve();
        cr->save();
        cr->clip();
        set_rgba(cr, fg, 0.12);
        cr->set_line_width(1.0);
        for (double hx = bx - bh; hx < bx + bw; hx += 6) {
          cr->move_to(hx, by + bh);
          cr->line_to(hx + bh, by);
        }
        cr->stroke();
        cr->restore();
      } else {
        if (on_now) {
          set_rgba(cr, hi, 0.30);
        } else {
          set_rgba(cr, fg, past ? 0.04 : 0.08);
        }
        cr->fill();
      }
      if (static_cast<int>(r) == sel_row_ && static_cast<int>(i) == sel_program_) {
        rounded_rect(cr, bx, by, std::max(1.0, bw), bh, 4);
        set_rgba(cr, hi, 1.0);
        cr->set_line_width(2.0);
        cr->stroke();
      }
      if (p.filler || bw < 24) {
        continue;
      }
      cr->save();
      cr->rectangle(bx + 6, by, bw - 10, bh);
      cr->clip();
      const double alpha = past ? 0.5 : 1.0;
      auto title = canvas_.create_pango_layout("");
      title->set_markup("<b>" + Glib::Markup::escape_text(p.title) + "</b>");
      title->set_width(static_cast<int>((bw - 10) * PANGO_SCALE));
      title->set_ellipsize(Pango::ELLIPSIZE_END);
      set_rgba(cr, fg, alpha);
      if (!p.episode_title.empty()) {
        cr->move_to(bx + 6, by + 3);
        title->show_in_cairo_context(cr);
        auto ep = canvas_.create_pango_layout(p.episode_title);
        ep->set_width(static_cast<int>((bw - 10) * PANGO_SCALE));
        ep->set_ellipsize(Pango::ELLIPSIZE_END);
        Pango::AttrList attrs;
        auto scale = Pango::Attribute::create_attr_scale(0.85);
        attrs.insert(scale);
        ep->set_attributes(attrs);
        set_rgba(cr, fg, alpha * 0.65);
        cr->move_to(bx + 6, by + bh / 2.0 + 1);
        ep->show_in_cairo_context(cr);
      } else {
        int pw = 0, ph = 0;
        title->get_pixel_size(pw, ph);
        cr->move_to(bx + 6, by + (bh - ph) / 2.0);
        title->show_in_cairo_context(cr);
      }
      cr->restore();
    }

    set_rgba(cr, fg, 0.08);
    cr->rectangle(0, y + kRowHeight - 1, w, 1);
    cr->fill();
  }

  // Column divider and the "now" line.
  set_rgba(cr, fg, 0.12);
  cr->rectangle(kColumn - 1, cy1, 1, cy2 - cy1);
  cr->fill();
  if (now >= start_ && now < start_ + kSpan) {
    cr->set_source_rgb(0.88, 0.11, 0.14);
    cr->rectangle(std::floor(x_of(now, w)) - 0.5, cy1, 2, cy2 - cy1);
    cr->fill();
  }
  return true;
}

// ---- input ------------------------------------------------------------------------------

GuideGridWindow::Hit GuideGridWindow::hit_test(double x, double y) const {
  Hit hit;
  const int r = static_cast<int>(y) / kRowHeight;
  if (y < 0 || r >= static_cast<int>(rows_.size())) {
    return hit;
  }
  hit.row = r;
  if (x < kColumn) {
    return hit;
  }
  const double w = canvas_.get_allocated_width();
  const auto t = start_ + static_cast<std::int64_t>((x - kColumn) * kSpan / (w - kColumn));
  const auto& programs = rows_[static_cast<size_t>(r)].programs;
  for (size_t i = 0; i < programs.size(); ++i) {
    if (programs[i].start <= t && t < programs[i].end) {
      hit.program = static_cast<int>(i);
      break;
    }
  }
  return hit;
}

bool GuideGridWindow::on_canvas_press(GdkEventButton* event) {
  if (!event || event->button != 1 || event->type != GDK_BUTTON_PRESS) {
    return false;
  }
  canvas_.grab_focus();
  const auto hit = hit_test(event->x, event->y);
  if (hit.row < 0) {
    return true;
  }
  select(hit.row, hit.program);
  if (event->x < kColumn) {
    activate(hit.row, -1);
  } else {
    activate(hit.row, hit.program);
  }
  return true;
}

bool GuideGridWindow::on_canvas_scroll(GdkEventScroll* event) {
  if (!event) {
    return false;
  }
  // Sideways scrolling (or Shift + wheel) moves through time.
  double dx = 0, dy = 0;
  if (event->direction == GDK_SCROLL_SMOOTH) {
    gdk_event_get_scroll_deltas(reinterpret_cast<GdkEvent*>(event), &dx, &dy);
  } else if (event->direction == GDK_SCROLL_LEFT) {
    dx = -1;
  } else if (event->direction == GDK_SCROLL_RIGHT) {
    dx = 1;
  } else if (event->direction == GDK_SCROLL_UP) {
    dy = -1;
  } else if (event->direction == GDK_SCROLL_DOWN) {
    dy = 1;
  }
  if (event->state & GDK_SHIFT_MASK) {
    dx = dx != 0 ? dx : dy;
    dy = 0;
  }
  if (std::fabs(dx) > std::fabs(dy) && dx != 0) {
    page(dx > 0 ? kSlot : -kSlot);
    return true;
  }
  return false;  // vertical: let the scroller handle it
}

bool GuideGridWindow::on_canvas_tooltip(int x, int y, bool keyboard,
                                        const Glib::RefPtr<Gtk::Tooltip>& tip) {
  Hit hit;
  if (keyboard) {
    hit = {sel_row_, sel_program_};
  } else {
    hit = hit_test(x, y);
  }
  if (hit.row < 0 || hit.program < 0) {
    return false;
  }
  const auto& p = rows_[static_cast<size_t>(hit.row)].programs[static_cast<size_t>(hit.program)];
  tip->set_text(describe(p));
  return true;
}

bool GuideGridWindow::on_key(GdkEventKey* event) {
  if (!event) {
    return false;
  }
  const int rows = static_cast<int>(rows_.size());
  if (event->keyval == GDK_KEY_Escape) {
    hide();
    return true;
  }
  if (rows == 0) {
    return false;
  }
  int r = sel_row_ < 0 ? 0 : sel_row_;
  const auto& programs = rows_[static_cast<size_t>(r)].programs;
  switch (event->keyval) {
    case GDK_KEY_Up:
      r = std::max(0, r - 1);
      break;
    case GDK_KEY_Down:
      r = std::min(rows - 1, sel_row_ < 0 ? 0 : r + 1);
      break;
    case GDK_KEY_Left:
      if (sel_program_ > 0) {
        select(r, sel_program_ - 1);
        if (programs[static_cast<size_t>(sel_program_)].start < start_) {
          page(-kStep);
        }
        return true;
      }
      page(-kStep);
      return true;
    case GDK_KEY_Right:
      if (sel_program_ + 1 < static_cast<int>(programs.size())) {
        select(r, sel_program_ + 1);
        if (programs[static_cast<size_t>(sel_program_)].start >= start_ + kSpan - kSlot) {
          page(kStep);
        }
        return true;
      }
      page(kStep);
      return true;
    case GDK_KEY_Page_Up:  // a day at a time
      page(-kDay);
      return true;
    case GDK_KEY_Page_Down:
      page(kDay);
      return true;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
      activate(r, sel_program_);
      return true;
    default:
      return false;
  }
  // Up/Down: keep the same time position in the new row.
  int program = -1;
  const auto& next = rows_[static_cast<size_t>(r)].programs;
  std::int64_t t = now_seconds();
  std::int64_t until = t + 1;  // the stretch the selection covers on screen
  if (sel_row_ >= 0 && sel_program_ >= 0) {
    const auto& cur = rows_[static_cast<size_t>(sel_row_)].programs[static_cast<size_t>(sel_program_)];
    t = std::max(cur.start, start_);
    until = std::max(cur.end, t + 1);
  }
  // The show on at that time; else the first one that overlaps the selection.
  for (size_t i = 0; i < next.size(); ++i) {
    if (next[i].start <= t && t < next[i].end) {
      program = static_cast<int>(i);
    }
  }
  for (size_t i = 0; program < 0 && i < next.size(); ++i) {
    if (next[i].start < until && next[i].end > t) {
      program = static_cast<int>(i);
    }
  }
  select(r, program);
  scroll_to_row(r);
  return true;
}

void GuideGridWindow::select(int row, int program) {
  sel_row_ = row;
  sel_program_ = program;
  sel_start_ = -1;
  if (row >= 0 && row < static_cast<int>(rows_.size()) && program >= 0 &&
      program < static_cast<int>(rows_[static_cast<size_t>(row)].programs.size())) {
    sel_start_ = rows_[static_cast<size_t>(row)].programs[static_cast<size_t>(program)].start;
  }
  update_labels();
  canvas_.queue_draw();
}

void GuideGridWindow::activate(int row, int program) {
  if (row < 0 || row >= static_cast<int>(rows_.size()) || !tune_) {
    return;
  }
  const auto& r = rows_[static_cast<size_t>(row)];
  if (program >= 0) {
    const auto& p = r.programs[static_cast<size_t>(program)];
    const auto now = now_seconds();
    if (!(p.start <= now && now < p.end)) {
      return;  // not on yet (or over): details only
    }
  }
  TV_LOG_INFO(log::kUi, "TV Guide: tuning to '{}'", r.name);
  tune_(r.channel_id);
}

void GuideGridWindow::scroll_to_row(int row) {
  auto adj = scroller_.get_vadjustment();
  const double top = row * kRowHeight;
  const double bottom = top + kRowHeight;
  if (top < adj->get_value()) {
    adj->set_value(top);
  } else if (bottom > adj->get_value() + adj->get_page_size()) {
    adj->set_value(bottom - adj->get_page_size());
  }
}

}  // namespace tv
