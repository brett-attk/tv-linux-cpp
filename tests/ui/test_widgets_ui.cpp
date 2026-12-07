// The main window's parts on their own: the channel list, the playback bar
// and View → TV Guide.

#include "ui_support.hpp"

#include "view/channel_list.hpp"
#include "view/channel_type_icon.hpp"
#include "view/guide_grid.hpp"
#include "view/playback_bar.hpp"

#include <ctime>

using namespace tv;
using namespace std::chrono_literals;

namespace {

Channel make(const std::string& id, const std::string& name, const std::string& url,
             bool favorite = false) {
  return Channel{name, url, id, favorite};
}

/** Sends a key press to `widget`'s window, as typing does. */
void press_key(Gtk::Widget& widget, guint keyval) {
  GdkEvent* event = gdk_event_new(GDK_KEY_PRESS);
  event->key.window = static_cast<GdkWindow*>(g_object_ref(widget.get_window()->gobj()));
  event->key.keyval = keyval;
  event->key.time = GDK_CURRENT_TIME;
  gtk_widget_event(widget.gobj(), event);
  gdk_event_free(event);
  ui::pump();
}

/** A right click on `row` of `list`. */
void right_click(Gtk::ListBox& list, Gtk::ListBoxRow& row) {
  GdkEvent* event = gdk_event_new(GDK_BUTTON_PRESS);
  event->button.window = static_cast<GdkWindow*>(g_object_ref(list.get_window()->gobj()));
  event->button.button = 3;
  event->button.x = 10;
  event->button.y = row.get_allocation().get_y() + 5;
  event->button.time = GDK_CURRENT_TIME;
  gtk_widget_event(GTK_WIDGET(list.gobj()), event);
  gdk_event_free(event);
  ui::pump();
}

/** The labels of every menu item on screen, with their tooltips. */
std::vector<std::pair<std::string, std::string>> menu_items() {
  std::vector<std::pair<std::string, std::string>> out;
  for (auto* top : Gtk::Window::list_toplevels()) {
    for (auto* item : ui::all<Gtk::MenuItem>(*top)) {
      out.emplace_back(ui::plain(item->get_label()), item->get_tooltip_text().raw());
    }
  }
  return out;
}

struct ListFixture {
  std::vector<std::string> played;
  int stops = 0;
  int edits = 0;
  int removes = 0;
  int favorites = 0;
  int rebuilds = 0;
  Gtk::Window window;
  ChannelListPane pane{[this](const std::string& id) { played.push_back(id); },
                       [this] { ++stops; },
                       [this] { ++edits; },
                       [this] { ++removes; },
                       [this] { ++favorites; }};

  ListFixture() {
    pane.set_rebuild_handler([this] { ++rebuilds; });
    window.set_default_size(320, 600);
    window.add(pane);
    window.show_all();
    pane.reload({make("v", "Sitcoms", std::string(kVirtualScheme) + "v1"),
                 make("m", "Jazz FM", std::string(kMusicScheme) + "m1"),
                 make("a", "2.1 KTVU", "http://192.168.1.27:5004/auto/v2.1", true),
                 make("b", "4.1 KRON", "http://192.168.1.27:5004/auto/v4.1")});
    ui::pump(80ms);
  }
  Gtk::ListBox& list() { return *ui::all<Gtk::ListBox>(pane).front(); }
  Gtk::ListBoxRow& row(int index) { return *list().get_row_at_index(index); }
  Gtk::Button& play_button(int index) {
    return *ui::all<Gtk::Button>(row(index)).back();
  }
};

}  // namespace

TEST_CASE("channel list groups channels and marks their type", "[ui][channels]") {
  ListFixture f;
  const auto text = ui::text_of(f.list());
  // Group titles, in the store's order.
  REQUIRE(text.find("Virtual") < text.find("Music"));
  REQUIRE(text.find("Music") < text.find("Over the Air"));
  REQUIRE(ui::shows(f.list(), "Sitcoms"));
  REQUIRE(ui::shows(f.list(), "2.1 KTVU"));
  // The type marks: TV set and headphones on scheduled channels only.
  REQUIRE(ui::all<ChannelTypeIcon>(f.row(0)).size() == 1);
  REQUIRE(ui::all<ChannelTypeIcon>(f.row(1)).size() == 1);
  REQUIRE(ui::all<ChannelTypeIcon>(f.row(2)).empty());
  REQUIRE(ui::all<ChannelTypeIcon>(f.row(0)).front()->get_tooltip_text() ==
          "Virtual channel (Jellyfin)");
  REQUIRE(ui::all<ChannelTypeIcon>(f.row(1)).front()->get_tooltip_text() ==
          "Music channel (Navidrome)");
}

TEST_CASE("channel list shows the guide line under a channel", "[ui][channels]") {
  ListFixture f;
  f.pane.set_guide_info("a", "Evening News · until 7:00 PM", "Evening News\nThe day's stories");
  ui::pump();
  REQUIRE(ui::shows(f.row(2), "Evening News · until 7:00 PM"));
  REQUIRE(f.row(2).get_tooltip_text() == "Evening News\nThe day's stories");
  // Clearing keeps the line's space, so the row never changes height.
  const int height = f.row(2).get_allocated_height();
  f.pane.set_guide_info("a", "", "");
  ui::pump(50ms);
  REQUIRE_FALSE(ui::shows(f.row(2), "Evening News"));
  REQUIRE(f.row(2).get_allocated_height() == height);
}

TEST_CASE("channel list plays and stops the selected channel", "[ui][channels]") {
  ListFixture f;
  REQUIRE_FALSE(f.play_button(3).is_sensitive());  // only the selected row has a button
  f.pane.select("b");
  ui::pump();
  REQUIRE(f.pane.selected_id() == "b");
  REQUIRE(f.play_button(3).get_tooltip_text() == "Play");
  f.play_button(3).clicked();
  REQUIRE(f.played == std::vector<std::string>{"b"});

  f.pane.set_playing("b");
  ui::pump();
  REQUIRE(f.play_button(3).get_tooltip_text() == "Stop");
  f.play_button(3).clicked();
  REQUIRE(f.stops == 1);
}

TEST_CASE("channel list menu fits the channel", "[ui][channels]") {
  ListFixture f;
  auto labels = [] {
    std::vector<std::string> out;
    for (const auto& [label, tip] : menu_items()) {
      out.push_back(label);
    }
    return out;
  };

  right_click(f.list(), f.row(2));  // a favorite tuner channel
  REQUIRE(f.pane.selected_id() == "a");
  REQUIRE(labels() == std::vector<std::string>{"Remove from favorites", "Edit", "Remove"});

  right_click(f.list(), f.row(0));  // a video channel
  REQUIRE(labels() ==
          std::vector<std::string>{"Favorite this channel", "Edit…", "Rebuild Schedule", "Remove"});
  REQUIRE(menu_items()[2].second.find("Check Jellyfin") == 0);

  right_click(f.list(), f.row(1));  // a music channel names its own service
  REQUIRE(menu_items()[2].second.find("Check Navidrome") == 0);

  for (auto* top : Gtk::Window::list_toplevels()) {
    for (auto* item : ui::all<Gtk::MenuItem>(*top)) {
      if (ui::plain(item->get_label()) == "Rebuild Schedule") {
        item->activate();
      }
    }
  }
  REQUIRE(f.rebuilds == 1);
}

TEST_CASE("playback bar shows what is playing and live channels", "[ui][playback]") {
  int prev = 0;
  int next = 0;
  int down = 0;
  int up = 0;
  int full = 0;
  std::vector<bool> mutes;
  std::vector<bool> oscs;
  Gtk::Window window;
  PlaybackBar bar([&] { ++prev; }, [&] { ++next; }, [&] { ++down; }, [&] { ++up; },
                  [&](bool m) { mutes.push_back(m); }, [&](bool o) { oscs.push_back(o); },
                  [&] { ++full; }, true);
  window.add(bar);
  window.show_all();
  ui::pump();

  auto* info = ui::all<Gtk::Image>(bar).front();
  for (auto* image : ui::all<Gtk::Image>(bar)) {
    if (!image->get_tooltip_markup().empty()) {
      info = image;
    }
  }
  REQUIRE(info->get_tooltip_markup() == "Nothing playing");
  REQUIRE_FALSE(info->is_sensitive());
  bar.set_now_playing(std::string("Sitcoms & More"));
  bar.set_now_show("Seinfeld · S4E11 · The Contest");
  REQUIRE(info->get_tooltip_markup() ==
          "<b>Now Playing:</b> Sitcoms &amp; More\n\nSeinfeld · S4E11 · The Contest");
  REQUIRE(info->is_sensitive());

  REQUIRE_FALSE(ui::shows(bar, "LIVE"));
  bar.set_live(true);
  REQUIRE(ui::shows(bar, "LIVE"));
  REQUIRE_FALSE(ui::button(bar, "OSC")->is_sensitive());  // no seeking on a schedule
  bar.set_live(false);
  REQUIRE(ui::button(bar, "OSC")->is_sensitive());

  bar.set_volume(40, true);
  REQUIRE(ui::button(bar, "Vol +")->get_tooltip_text() == "Volume 40% (muted)");

  ui::click(bar, "Next ▶");
  ui::click(bar, "Vol −");
  ui::click(bar, "Vol +");
  ui::click(bar, "Fullscreen");
  ui::click(bar, "Mute");
  REQUIRE(next == 1);
  REQUIRE(down == 1);
  REQUIRE(up == 1);
  REQUIRE(full == 1);
  REQUIRE(mutes == std::vector<bool>{true});
  // Showing the player's state does not act on it again.
  bar.set_muted(false);
  bar.set_osc_active(false);
  REQUIRE(mutes == std::vector<bool>{true});
  REQUIRE(oscs.empty());
}

namespace {

std::int64_t now_s() { return static_cast<std::int64_t>(std::time(nullptr)); }

std::vector<GuideRow> guide_rows() {
  const auto now = now_s();
  GuideRow news{"a", "2.1 KTVU", false, false, false,
                {{now - 600, now + 1200, "Evening News", "", "The day's stories", false},
                 {now + 1200, now + 3000, "Weather Hour", "", "", false}}};
  GuideRow sitcoms{"v", "Sitcoms", true, true, false,
                   {{now - 300, now + 900, "Seinfeld", "S4E11 · The Contest", "", false}}};
  return {news, sitcoms};
}

}  // namespace

TEST_CASE("TV guide moves with the keys and tunes to what is on now", "[ui][guide]") {
  Gtk::Window parent;
  std::vector<std::string> tuned;
  bool empty = false;
  GuideGridWindow guide(
      parent,
      [&](std::int64_t, std::int64_t) { return empty ? std::vector<GuideRow>{} : guide_rows(); },
      [&](const std::string& id) { tuned.push_back(id); });
  guide.show();
  guide.refresh();
  ui::pump(80ms);
  REQUIRE(ui::shows(guide, "Click a show that's on now to watch it"));

  press_key(guide, GDK_KEY_Down);  // first row, the show on now
  REQUIRE(ui::shows(guide, "2.1 KTVU · "));
  REQUIRE(ui::shows(guide, "Evening News"));
  press_key(guide, GDK_KEY_Right);  // the next show: details only
  REQUIRE(ui::shows(guide, "Weather Hour"));
  press_key(guide, GDK_KEY_Return);
  REQUIRE(tuned.empty());
  press_key(guide, GDK_KEY_Left);
  press_key(guide, GDK_KEY_Down);  // same time, next channel
  REQUIRE(ui::shows(guide, "Sitcoms · "));
  REQUIRE(ui::shows(guide, "Seinfeld · S4E11 · The Contest"));
  press_key(guide, GDK_KEY_Return);
  REQUIRE(tuned == std::vector<std::string>{"v"});

  // A guide with no channels says where to add some, and keys do nothing.
  empty = true;
  guide.refresh();
  ui::pump();
  REQUIRE(ui::shows(guide, "No channels yet. Add some from the Settings menu."));
  press_key(guide, GDK_KEY_Down);
  press_key(guide, GDK_KEY_Return);
  REQUIRE(tuned.size() == 1);

  press_key(guide, GDK_KEY_Escape);  // closes (the window is kept for next time)
  REQUIRE_FALSE(guide.get_visible());
}
