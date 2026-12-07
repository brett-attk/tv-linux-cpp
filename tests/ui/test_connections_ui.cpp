// Settings → Manage Connections…: the three tabs, driven like a person would
// (pick a tab, type, click), with fake network calls.

#include "ui_support.hpp"

#include "view/connections_dialog.hpp"

#include <atomic>
#include <memory>
#include <stdexcept>

using namespace tv;
using namespace std::chrono_literals;

namespace {

constexpr const char* kTuner = "http://192.168.1.27";

HdhrChannel channel(const std::string& number, const std::string& name) {
  HdhrChannel c;
  c.guide_number = number;
  c.guide_name = name;
  c.url = std::string(kTuner) + ":5004/auto/v" + number;
  return c;
}

/** Everything the panels report back, as the presenter would see it. */
struct Recorder {
  std::vector<std::vector<HdhrChannel>> added;
  std::vector<bool> shared;
  std::atomic<int> scans{0};
  std::atomic<int> fetches{0};
  std::string signed_in_user;
  int sign_outs = 0;
};

ServerLoginPanel::Config login(const std::string& service, Recorder& rec,
                               ServerLoginPanel::State state = {}) {
  ServerLoginPanel::Config c;
  c.service = service;
  c.placeholder = "http://server:8096";
  c.purpose = "Sign in to use your " + service + " library.";
  c.state = std::move(state);
  c.discover = [] {
    return std::vector<ConnectionPanel::Server>{
        {"Den · http://10.0.0.5:8096", "http://10.0.0.5:8096", ""}};
  };
  c.normalize = [](const std::string& url) {
    if (url.empty()) {
      throw std::runtime_error("Enter the server address.");
    }
    return url;
  };
  auto user = std::make_shared<std::string>();
  c.sign_in = [user](const std::string&, const std::string& name, const std::string& password) {
    if (password != "secret") {
      throw std::runtime_error("Wrong username or password.");
    }
    *user = name;
  };
  c.on_signed_in = [&rec, user] {
    rec.signed_in_user = *user;
    return ServerLoginPanel::State{true, "http://10.0.0.5:8096", "Den", *user};
  };
  c.on_sign_out = [&rec] {
    ++rec.sign_outs;
    return ServerLoginPanel::State{false, "http://10.0.0.5:8096", "Den", ""};
  };
  return c;
}

struct Fixture {
  Recorder rec;
  Gtk::Window parent;
  std::unique_ptr<ConnectionsDialog> dialog;

  void open(ConnectionsDialog::Tab tab, std::vector<std::string> existing = {},
            std::map<std::string, bool> consent = {}, ServerLoginPanel::State jf = {}) {
    HdhrPanel::Config h;
    h.existing_urls = std::move(existing);
    h.guide_consent = std::move(consent);
    h.on_add = [this](const std::vector<HdhrChannel>& selected,
                      const std::optional<std::string>&, bool share) {
      rec.added.push_back(selected);
      rec.shared.push_back(share);
      return true;
    };
    h.discover = [this] {
      ++rec.scans;
      return std::vector<ConnectionPanel::Server>{
          {"HDHR-1234", kTuner, "HDHomeRun FLEX 4K (1234)"}};
    };
    h.fetch_lineup = [this](const std::string& url) {
      ++rec.fetches;
      if (url.find("bad") != std::string::npos) {
        throw HdhrError("Could not reach the tuner");
      }
      return std::vector<HdhrChannel>{channel("2.1", "KTVU"), channel("4.1", "KRON"),
                                      channel("7.1", "KGO")};
    };
    dialog = std::make_unique<ConnectionsDialog>(parent, std::move(h), login("Jellyfin", rec, jf),
                                                 login("Navidrome", rec), tab);
    ui::pump();
  }

  Gtk::Notebook& notebook() { return *ui::all<Gtk::Notebook>(*dialog).front(); }
  Gtk::Widget& page() {
    auto& nb = notebook();
    return *nb.get_nth_page(nb.get_current_page());
  }
  Gtk::Entry& entry(const std::string& label) {
    auto* e = ui::field(page(), label);
    REQUIRE(e != nullptr);
    return *e;
  }
  std::vector<Gtk::CheckButton*> checks() {
    std::vector<Gtk::CheckButton*> out;
    for (auto* c : ui::all<Gtk::CheckButton>(page())) {
      if (!dynamic_cast<Gtk::RadioButton*>(c)) {
        out.push_back(c);
      }
    }
    return out;
  }
  Gtk::Switch& share() { return *ui::all<Gtk::Switch>(page()).front(); }
};

}  // namespace

TEST_CASE("Manage Connections scans a tab only when it is shown", "[ui][connections]") {
  Fixture f;
  f.open(ConnectionsDialog::Tab::Jellyfin);
  REQUIRE(ui::wait_for([&] { return ui::offers(f.page(), "Den · http://10.0.0.5:8096"); }));
  REQUIRE(f.rec.scans == 0);  // the HDHomeRun tab was never looked at

  f.notebook().set_current_page(0);
  REQUIRE(ui::wait_for([&] { return f.rec.scans == 1; }));
  REQUIRE(ui::wait_for([&] { return ui::offers(f.page(), "HDHR-1234"); }));
  // The found tuner's address is filled in, ready to fetch.
  REQUIRE(f.entry("Address:").get_text() == kTuner);

  f.notebook().set_current_page(1);
  f.notebook().set_current_page(0);
  ui::pump(50ms);
  REQUIRE(f.rec.scans == 1);  // once per window; Scan rescans
  ui::click(f.page(), "Scan");
  REQUIRE(ui::wait_for([&] { return f.rec.scans == 2; }));
}

TEST_CASE("HDHomeRun tab fetches a lineup and adds the checked channels", "[ui][connections]") {
  Fixture f;
  f.open(ConnectionsDialog::Tab::HdHomeRun);
  REQUIRE(ui::shows(f.page(), "No tuners added yet"));
  REQUIRE_FALSE(ui::button(f.page(), "Add selected")->is_sensitive());

  ui::click(f.page(), "Fetch lineup");
  REQUIRE(ui::wait_for([&] { return ui::shows(f.page(), "Found 3 channel(s)."); }));
  REQUIRE(ui::shows(f.page(), "2.1  KTVU"));
  REQUIRE(f.checks().size() == 3);
  REQUIRE_FALSE(ui::button(f.page(), "Add selected")->is_sensitive());  // nothing checked

  f.checks()[0]->set_active(true);
  f.checks()[2]->set_active(true);
  ui::click(f.page(), "Add selected");
  REQUIRE(f.rec.added.size() == 1);
  REQUIRE(f.rec.added[0].size() == 2);
  REQUIRE(f.rec.added[0][0].guide_name == "KTVU");
  REQUIRE(f.rec.added[0][1].guide_name == "KGO");
  REQUIRE_FALSE(f.rec.shared[0]);  // the guide switch starts off
  REQUIRE(ui::shows(f.page(), "Added 2 channel(s)."));
  // Added channels are marked, and the header names the tuner now in use.
  REQUIRE(ui::shows(f.page(), "KTVU  — already added"));
  REQUIRE(ui::shows(f.page(), "1 tuner in use: 192.168.1.27"));

  // Select all only checks what is not already there.
  ui::click(f.page(), "Select all");
  ui::click(f.page(), "Add selected");
  REQUIRE(f.rec.added.back().size() == 1);
  REQUIRE(f.rec.added.back()[0].guide_name == "KRON");
}

TEST_CASE("HDHomeRun tab saves only the guide answer for an added tuner",
          "[ui][connections]") {
  Fixture f;
  std::vector<std::string> existing;
  for (const auto& n : {"2.1", "4.1", "7.1"}) {
    existing.push_back(channel(n, "").url);
  }
  f.open(ConnectionsDialog::Tab::HdHomeRun, existing, {{kTuner, false}});
  REQUIRE(ui::shows(f.page(), "1 tuner in use: 192.168.1.27"));
  // The tuner in use is listed first, under the name the network gave it.
  REQUIRE(ui::wait_for([&] { return ui::offers(f.page(), "HDHR-1234 (in use)"); }));

  ui::click(f.page(), "Fetch lineup");
  REQUIRE(ui::wait_for([&] { return ui::shows(f.page(), "3 already in your list"); }));
  REQUIRE_FALSE(f.share().get_active());  // the saved answer
  REQUIRE_FALSE(ui::button(f.page(), "Add selected")->is_sensitive());

  f.share().set_active(true);
  ui::pump();
  ui::click(f.page(), "Save");  // the button says what it will do
  REQUIRE(f.rec.added.back().empty());
  REQUIRE(f.rec.shared.back());
  REQUIRE(ui::shows(f.page(), "Saved. The TV guide will be downloaded for this tuner."));
  REQUIRE_FALSE(ui::button(f.page(), "Add selected")->is_sensitive());  // nothing left to save
}

TEST_CASE("HDHomeRun tab reports a lineup that cannot be fetched", "[ui][connections]") {
  test::LogCapture logs;
  Fixture f;
  f.open(ConnectionsDialog::Tab::HdHomeRun);
  f.entry("Address:").set_text("http://bad-tuner");
  ui::click(f.page(), "Fetch lineup");
  REQUIRE(ui::wait_for([&] { return ui::shows(f.page(), "Fetch failed: Could not reach"); }));
  REQUIRE(f.checks().empty());
  REQUIRE(ui::button(f.page(), "Fetch lineup")->is_sensitive());  // can try again
  REQUIRE(logs.contains("HDHomeRun lineup fetch failed"));
}

TEST_CASE("HDHomeRun tab explains why the device ID is shared", "[ui][connections]") {
  Fixture f;
  f.open(ConnectionsDialog::Tab::HdHomeRun);
  std::string shown;
  ui::with_dialog([&] { ui::click(f.page(), "Why is this needed?"); },
                  [&](Gtk::Dialog& info) {
                    shown = ui::text_of(info);
                    info.response(Gtk::RESPONSE_CLOSE);
                  });
  REQUIRE(shown.find("Why share the device ID?") != std::string::npos);
  REQUIRE(shown.find("api.hdhomerun.com") != std::string::npos);
  REQUIRE(shown.find("live TV still plays") != std::string::npos);
  REQUIRE(shown.find("listings in the TV Guide window") != std::string::npos);
}

TEST_CASE("Jellyfin tab signs in and out and reports a wrong password",
          "[ui][connections]") {
  Fixture f;
  f.open(ConnectionsDialog::Tab::Jellyfin);
  REQUIRE(ui::shows(f.page(), "Not connected"));
  REQUIRE(ui::shows(f.page(), "Sign in to use your Jellyfin library."));
  REQUIRE(ui::button(f.page(), "Sign out") == nullptr);  // nothing to sign out of
  // The server found on the network is filled in.
  REQUIRE(ui::wait_for([&] { return f.entry("Address:").get_text() == "http://10.0.0.5:8096"; }));

  // Username first.
  ui::click(f.page(), "Sign in");
  REQUIRE(ui::shows(f.page(), "Enter your Jellyfin username."));

  f.entry("Username:").set_text("brett");
  f.entry("Password:").set_text("wrong");
  ui::click(f.page(), "Sign in");
  REQUIRE(ui::wait_for([&] { return ui::shows(f.page(), "Wrong username or password."); }));
  REQUIRE(ui::label_with(f.page(), "Wrong username")->get_style_context()->has_class("error"));
  REQUIRE(f.rec.signed_in_user.empty());

  f.entry("Password:").set_text("secret");
  ui::click(f.page(), "Sign in");
  REQUIRE(ui::wait_for([&] { return ui::shows(f.page(), "Signed in as brett on Den"); }));
  REQUIRE(f.rec.signed_in_user == "brett");
  REQUIRE(f.entry("Password:").get_text().empty());  // the password is not kept on screen
  REQUIRE(ui::offers(f.page(), "Den · http://10.0.0.5:8096 (in use)"));

  ui::click(f.page(), "Sign out");
  REQUIRE(f.rec.sign_outs == 1);
  REQUIRE(ui::shows(f.page(), "Not connected"));
  REQUIRE(ui::shows(f.page(), "Signed out of Jellyfin."));
}

TEST_CASE("Jellyfin tab shows the sign-in already saved", "[ui][connections]") {
  Fixture f;
  f.open(ConnectionsDialog::Tab::Jellyfin, {}, {},
         {true, "http://10.0.0.5:8096", "Den", "brett"});
  REQUIRE(ui::shows(f.page(), "Signed in as brett on Den"));
  REQUIRE(ui::button(f.page(), "Sign out") != nullptr);
  REQUIRE(f.entry("Username:").get_text() == "brett");
}

TEST_CASE("Manage Connections lines its tabs' labels up", "[ui][connections][layout]") {
  Fixture f;
  f.open(ConnectionsDialog::Tab::HdHomeRun);
  auto x_of = [&](int tab) {
    f.notebook().set_current_page(tab);
    ui::pump(50ms);
    int x = 0;
    int y = 0;
    f.entry("Address:").translate_coordinates(f.page(), 0, 0, x, y);
    return x;
  };
  const int hdhr = x_of(0);
  REQUIRE(hdhr > 0);
  REQUIRE(x_of(1) == hdhr);
  REQUIRE(x_of(2) == hdhr);
}
