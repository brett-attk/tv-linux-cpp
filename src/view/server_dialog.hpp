#pragma once

#include "infra/background.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include <gtkmm.h>

namespace tv {

/**
 * Settings → Jellyfin Server… / Navidrome Server…: type a server's address
 * (or pick one found on the LAN, where the service supports it) and sign in
 * with a username and password. The password goes only to `sign_in`, on a
 * worker thread, and is wiped afterwards; it is never stored.
 *
 * run() returns RESPONSE_OK after a successful sign-in (the caller's
 * `sign_in` has kept whatever it needs), kSignOut if the user chose to sign
 * out, or a cancel response.
 */
class ServerLoginDialog : public Gtk::Dialog {
 public:
  static constexpr int kSignOut = 1;

  struct Server {
    std::string label;    // "Living Room · http://192.168.1.40:8096"
    std::string address;  // base URL
  };

  struct Config {
    std::string service;      // "Jellyfin"
    std::string placeholder;  // "http://192.168.1.40:8096"
    std::string purpose;      // "Sign in to use your Jellyfin library for virtual channels."
    // Current sign-in, to prefill the form.
    bool signed_in = false;
    std::string server_url;
    std::string server_name;
    std::string user_name;
    /** LAN discovery (worker thread; may throw). Null: no server list. */
    std::function<std::vector<Server>()> discover;
    /** Address as typed -> canonical URL; throws std::exception with a message to show. */
    std::function<std::string(const std::string&)> normalize;
    /** Signs in (worker thread); throws std::exception with a message to show. */
    std::function<void(const std::string& server, const std::string& user,
                       const std::string& password)>
        sign_in;
  };

  ServerLoginDialog(Gtk::Window& parent, Config config);
  ~ServerLoginDialog() override;

 private:
  static constexpr int kSignIn = 2;

  void on_response_early(int response);
  void start_discovery();
  void on_discovered(std::vector<Server> servers, const std::string& error);
  void on_server_changed();
  void start_sign_in();
  void on_signed_in(bool ok, const std::string& error);
  void set_busy(bool busy);
  void set_status(const std::string& text, bool error = false);

  Config config_;
  std::vector<Server> servers_;
  bool busy_ = false;
  bool discovering_ = false;
  bool filling_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();

  Gtk::ComboBoxText server_combo_;
  Gtk::Button scan_btn_{"Scan"};
  Gtk::Entry url_entry_;
  Gtk::Entry user_entry_;
  Gtk::Entry password_entry_;
  Gtk::Label status_label_;
  Gtk::Button* sign_in_btn_ = nullptr;
};

}  // namespace tv
