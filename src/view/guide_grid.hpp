#pragma once

#include "model/hdhr_guide.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

/** One channel line of the guide grid. */
struct GuideRow {
  std::string channel_id;
  std::string name;
  bool favorite = false;
  bool virtual_channel = false;
  bool music = false;  // a music channel (headphones mark)
  std::vector<GuideProgram> programs;  // sorted by start
};

/**
 * View → TV Guide: a classic grid of channels by time, three hours per page,
 * covering HDHomeRun listings and virtual-channel schedules. Clicking a show
 * that is on now (or a channel name) tunes to it; any show can be selected
 * to read its details. The grid is drawn on one canvas, so it stays fast
 * with many channels.
 */
class GuideGridWindow : public Gtk::Window {
 public:
  using Listings = std::function<std::vector<GuideRow>(std::int64_t from, std::int64_t to)>;
  using Tune = std::function<void(const std::string& channel_id)>;

  GuideGridWindow(Gtk::Window& parent, Listings listings, Tune tune);
  ~GuideGridWindow() override;

  /** Reloads the listings for the page on screen. */
  void refresh();
  void set_playing(const std::optional<std::string>& channel_id);
  /** Shows the page that starts at the most recent half hour. */
  void jump_to_now();

 private:
  struct Hit {
    int row = -1;
    int program = -1;  // -1: the channel column or an empty stretch
  };

  bool draw_header(const Cairo::RefPtr<Cairo::Context>& cr);
  bool draw_rows(const Cairo::RefPtr<Cairo::Context>& cr);
  double x_of(std::int64_t t, double width) const;
  Hit hit_test(double x, double y) const;
  bool on_canvas_press(GdkEventButton* event);
  bool on_canvas_scroll(GdkEventScroll* event);
  bool on_canvas_tooltip(int x, int y, bool keyboard, const Glib::RefPtr<Gtk::Tooltip>& tip);
  bool on_key(GdkEventKey* event);
  void page(std::int64_t seconds);
  void select(int row, int program);
  void activate(int row, int program);
  void update_labels();
  void scroll_to_row(int row);
  std::string describe(const GuideProgram& p) const;
  Gdk::RGBA accent() const;

  Listings listings_;
  Tune tune_;
  std::vector<GuideRow> rows_;
  std::optional<std::string> playing_;
  std::int64_t start_ = 0;  // left edge of the page (Unix seconds)
  int sel_row_ = -1;
  int sel_program_ = -1;           // index into rows_[sel_row_].programs
  std::int64_t sel_start_ = -1;    // the selected show, kept across pages

  Gtk::Label date_label_;
  Gtk::Button earlier_btn_{"\xe2\x97\x80 Earlier"};
  Gtk::Button now_btn_{"Now"};
  Gtk::Button later_btn_{"Later \xe2\x96\xb6"};
  Gtk::DrawingArea header_;
  Gtk::ScrolledWindow scroller_;
  Gtk::DrawingArea canvas_;
  Gtk::Label details_;
  sigc::connection tick_;
};

}  // namespace tv
