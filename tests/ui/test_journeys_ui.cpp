// Whole-app journeys: the real main window, presenter, controllers and
// player, on a temporary profile, with the network replaced (Manage
// Connections' hooks; tuner addresses on a closed local port).

#include "ui_support.hpp"

#include "model/channel_store.hpp"
#include "model/settings.hpp"
#include "view/main_window.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>

using namespace tv;
using namespace std::chrono_literals;

namespace {

// Nothing listens here: status polls and playback fail fast and quietly.
constexpr const char* kTuner = "http://127.0.0.1:9";
// The tuner as the guide and its consent know it (the stream port dropped).
constexpr const char* kDevice = "http://127.0.0.1";

HdhrChannel channel(const std::string& number, const std::string& name) {
  HdhrChannel c;
  c.guide_number = number;
  c.guide_name = name;
  c.url = std::string(kTuner) + "/auto/v" + number;
  return c;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

/** A fresh profile and the app's main window on it. */
struct App {
  test::TempDir dir{"tv-cpp-ui-journey"};
  std::unique_ptr<MainWindow> window;

  App() {
    ::setenv("XDG_CONFIG_HOME", (dir.path() / "config").c_str(), 1);
    ::setenv("XDG_STATE_HOME", (dir.path() / "state").c_str(), 1);
    ::setenv("XDG_CACHE_HOME", (dir.path() / "cache").c_str(), 1);
    start();
  }
  ~App() { quit(); }

  void start() {
    ConnectionHooks hooks;
    hooks.discover_tuners = [] {
      return std::vector<ConnectionPanel::Server>{{"HDHR-TEST", kTuner, ""}};
    };
    hooks.fetch_lineup = [](const std::string&) {
      return std::vector<HdhrChannel>{channel("2.1", "KTVU"), channel("4.1", "KRON"),
                                      channel("7.1", "KGO")};
    };
    hooks.discover_jellyfin = [] { return std::vector<ConnectionPanel::Server>{}; };
    hooks.discover_navidrome = [] { return std::vector<ConnectionPanel::Server>{}; };
    window = std::make_unique<MainWindow>(std::move(hooks));
    window->set_default_size(900, 600);
    window->show_all();
    ui::pump(150ms);
  }
  /** Closes the window and waits for its background work (saves included). */
  void quit() {
    if (!window) {
      return;
    }
    window->hide();
    window.reset();
    REQUIRE(tv::bg::wait_for_idle(test::scaled(5s)));
    ui::pump(50ms);
  }

  Gtk::ListBox& list() { return *ui::all<Gtk::ListBox>(window->channels()).front(); }
  std::string listed() { return ui::text_of(list()); }

  /** The Settings menu item `label`. */
  Gtk::MenuItem* menu_item(const std::string& label) {
    for (auto* top : Gtk::Window::list_toplevels()) {
      for (auto* item : ui::all<Gtk::MenuItem>(*top)) {
        if (ui::plain(item->get_label()) == label) {
          return item;
        }
      }
    }
    return nullptr;
  }
  std::vector<std::string> settings_menu() { return menu("Settings"); }
  std::vector<std::string> help_menu() { return menu("Help"); }
  /** The labels in the menu bar, left to right. */
  std::vector<std::string> menu_bar() {
    std::vector<std::string> out;
    for (auto* child : window->menu_bar().get_children()) {
      out.push_back(ui::plain(dynamic_cast<Gtk::MenuItem*>(child)->get_label()));
    }
    return out;
  }
  /** The items of the menu bar's menu `title`, separators as "---". */
  std::vector<std::string> menu(const std::string& title) {
    std::vector<std::string> out;
    auto* root = menu_item(title);
    REQUIRE(root != nullptr);
    for (auto* child : root->get_submenu()->get_children()) {
      if (auto* item = dynamic_cast<Gtk::MenuItem*>(child)) {
        out.push_back(dynamic_cast<Gtk::SeparatorMenuItem*>(child) ? "---"
                                                                   : ui::plain(item->get_label()));
      }
    }
    return out;
  }

  /** Settings → Manage Connections…, handled by `use` while it is open. */
  void manage_connections(const std::function<void(Gtk::Dialog&)>& use) {
    ui::with_dialog([&] { menu_item("Manage Connections…")->activate(); },
                    [&](Gtk::Dialog& dialog) {
                      use(dialog);
                      dialog.response(Gtk::RESPONSE_CLOSE);
                    });
    ui::pump();
  }

  /** Adds the tuner's channels `indexes` from the HDHomeRun tab. */
  void add_tuner_channels(std::vector<int> indexes, bool share_guide = false) {
    manage_connections([&](Gtk::Dialog& d) {
      // The tab scans on opening and fills in the tuner it found.
      REQUIRE(ui::wait_for([&] { return ui::offers(d, "HDHR-TEST"); }));
      ui::click(d, "Fetch lineup");
      REQUIRE(ui::wait_for([&] { return ui::shows(d, "Found 3 channel(s)"); }));
      std::vector<Gtk::CheckButton*> checks;
      for (auto* c : ui::all<Gtk::CheckButton>(d)) {
        if (!dynamic_cast<Gtk::RadioButton*>(c) && c->is_sensitive()) {
          checks.push_back(c);
        }
      }
      for (int i : indexes) {
        checks.at(static_cast<size_t>(i))->set_active(true);
      }
      ui::all<Gtk::Switch>(d).front()->set_active(share_guide);
      ui::pump();
      ui::click(d, indexes.empty() ? "Save" : "Add selected");
      ui::pump();
    });
  }

  Gtk::Image& info_icon() {
    Gtk::Image* found = nullptr;
    for (auto* image : ui::all<Gtk::Image>(window->controls())) {
      if (!image->get_tooltip_markup().empty()) {
        found = image;
      }
    }
    REQUIRE(found != nullptr);
    return *found;
  }
  std::string now_playing() { return info_icon().get_tooltip_markup().raw(); }

  /** A right click on row `index` of the channel list (opens its menu). */
  void right_click(int index) {
    auto& row = *list().get_row_at_index(index);
    GdkEvent* event = gdk_event_new(GDK_BUTTON_PRESS);
    event->button.window = static_cast<GdkWindow*>(g_object_ref(list().get_window()->gobj()));
    event->button.button = 3;
    event->button.x = 10;
    event->button.y = row.get_allocation().get_y() + 5;
    event->button.time = GDK_CURRENT_TIME;
    gtk_widget_event(GTK_WIDGET(list().gobj()), event);
    gdk_event_free(event);
    ui::pump();
  }

  void key(guint keyval) {
    GdkEvent* event = gdk_event_new(GDK_KEY_PRESS);
    event->key.window = static_cast<GdkWindow*>(g_object_ref(window->get_window()->gobj()));
    event->key.keyval = keyval;
    event->key.time = GDK_CURRENT_TIME;
    gtk_widget_event(GTK_WIDGET(window->gobj()), event);
    gdk_event_free(event);
    ui::pump();
  }
};

}  // namespace

TEST_CASE("first start: an empty list and the menus", "[ui][journey]") {
  App app;
  REQUIRE(app.list().get_children().empty());
  REQUIRE(app.menu_bar() == std::vector<std::string>{"Settings", "View", "Help"});
  REQUIRE(app.settings_menu() ==
          std::vector<std::string>{"Manage Connections…", "---", "Add Virtual Channel…", "---",
                                   "Refresh Guide and Signal Data"});
  REQUIRE(app.help_menu() == std::vector<std::string>{"About…"});
  REQUIRE(app.now_playing() == "Nothing playing");
}

TEST_CASE("channels added from Manage Connections are listed and kept", "[ui][journey]") {
  App app;
  app.add_tuner_channels({0, 2});
  REQUIRE(app.listed().find("2.1  KTVU") != std::string::npos);
  REQUIRE(app.listed().find("7.1  KGO") != std::string::npos);
  REQUIRE(app.listed().find("KRON") == std::string::npos);

  // Saved in the background, and there at the next start.
  app.quit();
  const auto saved = read_file(app.dir.path() / "config" / "tv-cpp" / "channels.json");
  REQUIRE(saved.find("KTVU") != std::string::npos);
  REQUIRE(saved.find("KGO") != std::string::npos);
  app.start();
  REQUIRE(app.listed().find("2.1  KTVU") != std::string::npos);
  REQUIRE(app.listed().find("Over the Air") != std::string::npos);
}

TEST_CASE("the TV guide answer is saved per tuner", "[ui][journey]") {
  App app;
  app.add_tuner_channels({0}, true);
  app.quit();
  const auto settings = read_file(app.dir.path() / "config" / "tv-cpp" / "settings.json");
  REQUIRE(settings.find("guide_consent") != std::string::npos);
  REQUIRE(settings.find(std::string("\"") + kDevice + "\": true") != std::string::npos);

  // Turned off again from the same tab: Save, without adding channels.
  app.start();
  app.add_tuner_channels({}, false);
  app.quit();
  REQUIRE(AppSettings::load().guide_consent.count(kDevice) == 1);
  REQUIRE_FALSE(AppSettings::load().guide_consent_for(kDevice));
}

TEST_CASE("tune, change channel and remove the one playing", "[ui][journey]") {
  App app;
  app.add_tuner_channels({0, 1, 2});
  auto& channels = app.window->channels();

  auto rows = app.list().get_children();
  REQUIRE(rows.size() == 3);
  app.list().select_row(*app.list().get_row_at_index(0));
  ui::pump();
  const auto first = channels.selected_id();
  REQUIRE(first);
  // The selected row's play button.
  ui::all<Gtk::Button>(*app.list().get_row_at_index(0)).back()->clicked();
  ui::pump(100ms);
  REQUIRE(app.now_playing().find("2.1  KTVU") != std::string::npos);

  app.key(GDK_KEY_Page_Down);  // next channel
  REQUIRE(app.now_playing().find("4.1  KRON") != std::string::npos);
  app.key(GDK_KEY_Page_Up);
  REQUIRE(app.now_playing().find("2.1  KTVU") != std::string::npos);

  // Remove what is playing: asked first, then playback stops.
  app.list().select_row(*app.list().get_row_at_index(0));
  ui::pump();
  std::string question;
  app.right_click(0);
  ui::with_dialog([&] { app.menu_item("Remove")->activate(); },
                  [&](Gtk::Dialog& d) {
                    question = ui::text_of(d);
                    d.response(Gtk::RESPONSE_OK);
                  });
  REQUIRE(question.find("Remove channel \"2.1  KTVU\"?") != std::string::npos);
  REQUIRE(app.listed().find("KTVU") == std::string::npos);
  REQUIRE(app.list().get_children().size() == 2);
  REQUIRE(app.now_playing() == "Nothing playing");
}

TEST_CASE("Add Virtual Channel says to set up a connection first", "[ui][journey]") {
  App app;
  std::string shown;
  bool next_enabled = true;
  ui::with_dialog([&] { app.menu_item("Add Virtual Channel…")->activate(); },
                  [&](Gtk::Dialog& wizard) {
                    shown = ui::text_of(wizard);
                    next_enabled = ui::button(wizard, "Next")->is_sensitive();
                    wizard.response(Gtk::RESPONSE_CANCEL);
                  });
  REQUIRE(shown.find("Set up a Jellyfin connection first.") != std::string::npos);
  REQUIRE(shown.find("Set up a Navidrome connection first.") != std::string::npos);
  REQUIRE_FALSE(next_enabled);
  REQUIRE(app.list().get_children().empty());
}

TEST_CASE("edit and favorite a channel from its menu", "[ui][journey]") {
  App app;
  app.add_tuner_channels({0, 1});

  // Edit: a blank name is refused, then the new name is listed and saved.
  app.right_click(1);
  std::string refused;
  ui::with_dialog([&] { app.menu_item("Edit")->activate(); },
                  [&](Gtk::Dialog& d) {
                    Gtk::Entry* name = ui::field(d, "Channel name:");
                    REQUIRE(name != nullptr);
                    REQUIRE(name->get_text() == "4.1  KRON");
                    REQUIRE(ui::field(d, "URL:")->get_text() == std::string(kTuner) + "/auto/v4.1");
                    name->set_text("");
                    d.response(Gtk::RESPONSE_OK);  // checked, then shown again with an error
                    // Answer again once the dialog is back up.
                    Glib::signal_timeout().connect_once(
                        [&refused, &d, name] {
                          refused = ui::text_of(d);
                          name->set_text("KRON 4 News");
                          d.response(Gtk::RESPONSE_OK);
                        },
                        100);
                  });
  REQUIRE(refused.find("Enter a channel name.") != std::string::npos);
  REQUIRE(app.listed().find("KRON 4 News") != std::string::npos);

  // Favorite: the menu offers the opposite next time.
  app.right_click(0);
  app.menu_item("Favorite this channel")->activate();
  ui::pump();
  app.right_click(0);
  REQUIRE(app.menu_item("Remove from favorites") != nullptr);

  app.quit();
  ChannelStore saved(app.dir.path() / "config" / "tv-cpp" / "channels.json");
  bool renamed = false;
  bool favorite = false;
  for (const auto& c : saved.list()) {
    renamed = renamed || c.name == "KRON 4 News";
    favorite = favorite || c.favorite;
  }
  REQUIRE(renamed);
  REQUIRE(favorite);
}

TEST_CASE("keyboard: volume, mute, TV guide and fullscreen", "[ui][journey]") {
  App app;
  app.add_tuner_channels({0});
  ui::all<Gtk::Button>(*app.list().get_row_at_index(0)).back()->clicked();
  ui::pump(100ms);

  auto mute = [&] { return ui::toggle(app.window->controls(), "Mute")->get_active(); };
  REQUIRE_FALSE(mute());
  app.key(GDK_KEY_m);
  REQUIRE(ui::wait_for([&] { return mute(); }));
  app.key(GDK_KEY_m);
  REQUIRE(ui::wait_for([&] { return !mute(); }));
  app.key(GDK_KEY_minus);
  app.key(GDK_KEY_plus);
  REQUIRE(ui::wait_for([&] {
    return ui::button(app.window->controls(), "Vol +")->get_tooltip_text().find("Volume ") == 0;
  }));

  // G opens the TV guide with the playing channel's row.
  app.key(GDK_KEY_g);
  Gtk::Window* guide = nullptr;
  REQUIRE(ui::wait_for([&] {
    for (auto* w : Gtk::Window::list_toplevels()) {
      if (w->get_title() == "TV Guide" && w->get_visible()) {
        guide = w;
      }
    }
    return guide != nullptr;
  }));
  guide->hide();
  ui::pump();

  // F toggles fullscreen chrome: the channel list and controls hide.
  app.key(GDK_KEY_f);
  REQUIRE(ui::wait_for([&] { return !app.window->channels().get_visible(); }));
  app.key(GDK_KEY_Escape);
  REQUIRE(ui::wait_for([&] { return app.window->channels().get_visible(); }));
}

TEST_CASE("Settings menu: refresh the guide", "[ui][journey]") {
  test::LogCapture logs;
  App app;
  app.add_tuner_channels({0});
  app.menu_item("Refresh Guide and Signal Data")->activate();
  ui::pump(100ms);
  REQUIRE(app.window->get_visible());
}

TEST_CASE("Help → About…: name, version, license and links", "[ui][journey]") {
  App app;
  std::string about;
  std::vector<std::string> links;
  bool has_credits = false;
  ui::with_dialog([&] { app.menu_item("About…")->activate(); },
                  [&](Gtk::Dialog& d) {
                    about = ui::text_of(d);
                    for (auto* button : ui::all<Gtk::Button>(d)) {
                      if (button->get_visible() && ui::plain(button->get_label()) == "Credits") {
                        has_credits = true;
                      }
                    }
                    if (auto* a = dynamic_cast<Gtk::AboutDialog*>(&d)) {
                      links.push_back(a->get_website());  // GTK shows it as a label link
                    }
                    for (auto* link : ui::all<Gtk::LinkButton>(d)) {
                      links.push_back(link->get_uri());
                    }
                    d.response(Gtk::RESPONSE_CLOSE);
                  });
  REQUIRE(about.find("Bun-Bun TV App") != std::string::npos);
  REQUIRE(about.find(TV_CPP_VERSION) != std::string::npos);
  REQUIRE(about.find("Copyright © 2026") != std::string::npos);
  REQUIRE(std::find(links.begin(), links.end(), "https://github.com/brett-attk/tv-linux-cpp") !=
          links.end());
  REQUIRE(std::find(links.begin(), links.end(),
                    "https://github.com/brett-attk/tv-linux-cpp/issues") != links.end());
  REQUIRE_FALSE(has_credits);
}
