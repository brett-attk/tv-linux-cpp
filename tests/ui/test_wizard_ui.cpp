// Settings → Add Virtual Channel… (and Edit…): the wizard, step by step, with
// fake Jellyfin and Navidrome libraries.

#include "ui_support.hpp"

#include "view/virtual_wizard.hpp"

#include <atomic>
#include <memory>

using namespace tv;
using namespace std::chrono_literals;

namespace {

/** A library with a few entries of every kind; no network. */
class FakeLibrary : public MediaProvider {
 public:
  explicit FakeLibrary(Provider kind, bool signed_in) : kind_(kind), signed_in_(signed_in) {}

  Provider kind() const override { return kind_; }
  std::string service_name() const override {
    return kind_ == Provider::Navidrome ? "Navidrome" : "Jellyfin";
  }
  std::string sign_in_hint() const override { return ""; }
  bool signed_in() const override { return signed_in_; }
  std::vector<SourceKind> source_kinds() const override {
    if (kind_ == Provider::Navidrome) {
      return {SourceKind::Playlist, SourceKind::Artist, SourceKind::Album, SourceKind::Genre};
    }
    return {SourceKind::Series, SourceKind::Movie, SourceKind::Genre, SourceKind::Collection};
  }
  std::vector<LibraryEntry> browse(SourceKind kind) const override {
    ++browses;
    switch (kind) {
      case SourceKind::Series:
        return {{"s1", "Seinfeld (1989)", "9 seasons"}, {"s2", "Taxi (1978)", "5 seasons"}};
      case SourceKind::Playlist:
        return {{"p1", "Road Trip", "40 songs"}, {"p2", "Focus", "25 songs"}};
      case SourceKind::Genre:
        return {{"Jazz", "Jazz", ""}};
      default:
        return {{"x1", "Something", ""}};
    }
  }
  std::vector<PoolItem> fetch_pool(const VirtualChannelDef& def) const override {
    std::vector<PoolItem> out;
    for (const auto& source : def.sources) {
      for (int i = 1; i <= 3; ++i) {
        PoolItem item;
        item.id = source.id + "-" + std::to_string(i);
        item.title = source.label;
        item.episode_title = "S1E" + std::to_string(i);
        item.series_id = source.id;
        item.season = 1;
        item.episode = i;
        item.runtime = 1320;
        out.push_back(item);
      }
    }
    return out;
  }
  MediaRequest media(const PoolItem&) const override { return {}; }
  ItemStatus check_item(const std::string&) const override { return {}; }

  void set_signed_in(bool in) { signed_in_ = in; }
  mutable std::atomic<int> browses{0};

 private:
  Provider kind_;
  std::atomic<bool> signed_in_;
};

struct Fixture {
  std::shared_ptr<FakeLibrary> jellyfin;
  std::shared_ptr<FakeLibrary> navidrome;
  std::vector<Provider> opened;  // Manage Connections, by tab
  Gtk::Window parent;
  std::unique_ptr<VirtualWizard> wizard;
  bool created = false;

  Fixture(bool jf, bool nd)
      : jellyfin(std::make_shared<FakeLibrary>(Provider::Jellyfin, jf)),
        navidrome(std::make_shared<FakeLibrary>(Provider::Navidrome, nd)) {
    wizard = std::make_unique<VirtualWizard>(
        parent,
        [this](Provider k) -> ProviderPtr {
          return k == Provider::Navidrome ? ProviderPtr(navidrome) : ProviderPtr(jellyfin);
        },
        [this](Provider k, Gtk::Window&) {
          opened.push_back(k);
          (k == Provider::Navidrome ? navidrome : jellyfin)->set_signed_in(true);  // signs in
        });
    watch();
  }
  Fixture(std::shared_ptr<FakeLibrary> source, const VirtualChannelDef& existing)
      : jellyfin(source) {
    wizard = std::make_unique<VirtualWizard>(parent, source, existing);
    watch();
  }
  void watch() {
    wizard->signal_response().connect([this](int r) { created = r == Gtk::RESPONSE_OK; });
    wizard->show();
    ui::pump(80ms);
  }

  /** The page on screen now (the others are kept in a stack). */
  Gtk::Widget& page() {
    auto* stack = ui::all<Gtk::Stack>(*wizard).front();
    return *stack->get_visible_child();
  }
  void next() {
    ui::click(*wizard, "Next");
    ui::pump();
  }
  void back() {
    ui::click(*wizard, "Back");
    ui::pump();
  }
  void choose(const std::string& radio) {
    auto* r = ui::toggle<Gtk::RadioButton>(page(), radio);
    INFO("radio: " << radio);
    REQUIRE(r != nullptr);
    r->set_active(true);
    ui::pump();
  }
  /** The choice list's rows as "[x] label". */
  std::vector<std::string> rows() {
    std::vector<std::string> out;
    auto* view = ui::all<Gtk::TreeView>(page()).front();
    for (const auto& row : view->get_model()->children()) {
      bool on = false;
      Glib::ustring label;
      row.get_value(0, on);
      row.get_value(1, label);
      out.push_back(std::string(on ? "[x] " : "[ ] ") + label.raw());
    }
    return out;
  }
  /** Ticks row `index` of the choice list, as a click on its check box does. */
  void tick(int index) {
    auto* view = ui::all<Gtk::TreeView>(page()).front();
    for (auto* column : view->get_columns()) {
      for (auto* cell : column->get_cells()) {
        if (auto* check = dynamic_cast<Gtk::CellRendererToggle*>(cell)) {
          const std::string path = std::to_string(index);
          g_signal_emit_by_name(check->gobj(), "toggled", path.c_str());
          ui::pump();
          return;
        }
      }
    }
    FAIL("no check box column");
  }
  bool loaded() { return !rows().empty(); }
  Gtk::Button& next_button() { return *ui::button(*wizard, "Next"); }
};

}  // namespace

TEST_CASE("wizard offers only the types with a connection", "[ui][wizard]") {
  Fixture f(true, false);
  REQUIRE(ui::shows(f.page(), "What kind of channel?"));
  auto* video = ui::toggle<Gtk::RadioButton>(f.page(), "Video channel");
  auto* music = ui::toggle<Gtk::RadioButton>(f.page(), "Music channel");
  REQUIRE(video != nullptr);
  REQUIRE(music != nullptr);
  REQUIRE(video->get_active());
  REQUIRE(video->is_sensitive());
  REQUIRE_FALSE(music->is_sensitive());
  REQUIRE(ui::shows(f.page(), "Set up a Navidrome connection first."));
  REQUIRE_FALSE(ui::shows(f.page(), "Set up a Jellyfin connection first."));
  REQUIRE(f.next_button().is_sensitive());
  REQUIRE_FALSE(ui::button(*f.wizard, "Back")->is_sensitive());

  // Setting up the connection from the wizard makes the type available.
  ui::click(f.page(), "Manage Connections…");
  ui::pump();
  REQUIRE(f.opened == std::vector<Provider>{Provider::Navidrome});
  REQUIRE(music->is_sensitive());
  REQUIRE_FALSE(ui::shows(f.page(), "Set up a Navidrome connection first."));
}

TEST_CASE("wizard cannot go on with no connection set up", "[ui][wizard]") {
  Fixture f(false, false);
  REQUIRE(ui::shows(f.page(), "Set up a Jellyfin connection first."));
  REQUIRE(ui::shows(f.page(), "Set up a Navidrome connection first."));
  REQUIRE_FALSE(f.next_button().is_sensitive());
}

TEST_CASE("wizard makes a video channel from chosen shows", "[ui][wizard]") {
  Fixture f(true, true);
  f.next();
  REQUIRE(ui::shows(f.page(), "What should this channel air?"));
  f.choose("Pick TV shows");
  f.next();

  REQUIRE(ui::wait_for([&] { return f.loaded(); }));
  REQUIRE(f.rows() == std::vector<std::string>{"[ ] Seinfeld (1989)", "[ ] Taxi (1978)"});
  REQUIRE_FALSE(f.next_button().is_sensitive());  // pick at least one
  f.tick(0);
  REQUIRE(f.rows().front() == "[x] Seinfeld (1989)");
  REQUIRE(f.next_button().is_sensitive());
  f.next();

  // The name follows the choice until it is typed over.
  REQUIRE(ui::shows(f.page(), "Channel options"));
  REQUIRE(ui::field(f.page(), "Name:")->get_text() == "Seinfeld (1989)");
  ui::field(f.page(), "Name:")->set_text("Sitcoms");
  f.next();

  REQUIRE(ui::wait_for([&] { return ui::button(*f.wizard, "Create") &&
                                    ui::button(*f.wizard, "Create")->is_sensitive(); }));
  ui::click(*f.wizard, "Create");
  REQUIRE(f.created);
  const auto& def = f.wizard->definition();
  REQUIRE(def.name == "Sitcoms");
  REQUIRE(def.provider == Provider::Jellyfin);
  REQUIRE(def.sources.size() == 1);
  REQUIRE(def.sources[0].id == "s1");
  REQUIRE(def.sources[0].kind == SourceKind::Series);
  REQUIRE(f.wizard->pool().size() == 3);
}

TEST_CASE("wizard forgets the other library's choices when the type changes",
          "[ui][wizard]") {
  Fixture f(true, true);
  f.next();
  f.choose("Pick TV shows");
  f.next();
  REQUIRE(ui::wait_for([&] { return f.loaded(); }));
  f.tick(1);

  f.back();  // What to air
  f.back();  // Type
  REQUIRE(ui::shows(f.page(), "What kind of channel?"));
  f.choose("Music channel");
  f.next();
  REQUIRE(ui::shows(f.page(), "What should this channel play?"));
  REQUIRE(ui::toggle<Gtk::RadioButton>(f.page(), "Pick TV shows") == nullptr);
  REQUIRE(ui::toggle<Gtk::RadioButton>(f.page(), "Playlists") != nullptr);
  f.choose("Playlists");
  f.next();
  REQUIRE(ui::wait_for([&] { return f.loaded(); }));
  REQUIRE(f.rows() == std::vector<std::string>{"[ ] Road Trip", "[ ] Focus"});
  REQUIRE_FALSE(f.next_button().is_sensitive());
}

TEST_CASE("wizard keeps its size from step to step", "[ui][wizard][layout]") {
  Fixture f(true, true);
  const auto size = ui::size_of(*f.wizard);
  REQUIRE(size.first > 0);
  auto same = [&] {
    ui::pump(80ms);
    INFO("step: " << ui::text_of(f.page()).substr(0, 40));
    REQUIRE(ui::size_of(*f.wizard) == size);
  };
  f.next();  // What to air (video)
  same();
  f.next();  // Choose
  REQUIRE(ui::wait_for([&] { return f.loaded(); }));
  f.tick(0);
  same();
  f.next();  // Options
  same();
  f.back();
  f.back();
  f.back();  // Type
  f.choose("Music channel");
  f.next();  // What to air (music)
  same();
  f.choose("Playlists");
  f.next();
  REQUIRE(ui::wait_for([&] { return f.loaded(); }));
  f.tick(0);
  f.next();  // Options (music)
  same();
}

TEST_CASE("wizard edits a channel without asking its type again", "[ui][wizard]") {
  auto library = std::make_shared<FakeLibrary>(Provider::Jellyfin, true);
  VirtualChannelDef existing = default_def(Provider::Jellyfin);
  existing.vid = "v1";
  existing.name = "Sitcoms";
  existing.sources = {{SourceKind::Series, "s2", "Taxi (1978)"}};
  Fixture f(library, existing);
  REQUIRE(f.wizard->get_title() == "Edit Virtual Channel");
  REQUIRE(ui::shows(f.page(), "What should this channel air?"));
  REQUIRE_FALSE(ui::button(*f.wizard, "Back")->is_sensitive());  // the type is fixed

  f.next();
  REQUIRE(ui::wait_for([&] { return f.loaded(); }));
  REQUIRE(f.rows() == std::vector<std::string>{"[ ] Seinfeld (1989)", "[x] Taxi (1978)"});
  f.next();
  REQUIRE(ui::field(f.page(), "Name:")->get_text() == "Sitcoms");  // kept, not suggested
  f.next();
  REQUIRE(ui::wait_for([&] { return ui::button(*f.wizard, "Save") &&
                                    ui::button(*f.wizard, "Save")->is_sensitive(); }));
  ui::click(*f.wizard, "Save");
  REQUIRE(f.created);
  REQUIRE(f.wizard->definition().vid == "v1");
  REQUIRE(f.wizard->definition().name == "Sitcoms");
}
