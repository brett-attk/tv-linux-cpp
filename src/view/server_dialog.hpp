#pragma once

#include "view/connection_panel.hpp"

#include <functional>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

/**
 * The Jellyfin and Navidrome tabs of Manage Connections: pick a server found
 * on the LAN (or type its address) and sign in with a username and password.
 * The password goes only to `sign_in`, on a worker thread, and is wiped
 * afterwards; it is never stored.
 */
class ServerLoginPanel : public ConnectionPanel {
 public:
  /** What is signed in now (shown in the header, used to prefill). */
  struct State {
    bool signed_in = false;
    std::string server_url;
    std::string server_name;
    std::string user_name;
  };

  struct Config {
    std::string service;      // "Jellyfin"
    std::string placeholder;  // "http://192.168.1.40:8096"
    std::string purpose;      // "Sign in to use your Jellyfin library for virtual channels."
    State state;
    /** LAN discovery (worker thread; may throw). */
    std::function<std::vector<Server>()> discover;
    /** Address as typed -> canonical URL; throws std::exception with a message to show. */
    std::function<std::string(const std::string&)> normalize;
    /** Signs in (worker thread); throws std::exception with a message to show. */
    std::function<void(const std::string& server, const std::string& user,
                       const std::string& password)>
        sign_in;
    /** UI thread, after `sign_in` succeeded: keep the sign-in; returns the new state. */
    std::function<State()> on_signed_in;
    /** UI thread: forget the sign-in; returns the new state. */
    std::function<State()> on_sign_out;
  };

  explicit ServerLoginPanel(Config config);

 protected:
  std::vector<Server> servers_in_use() const override;
  bool busy() const override { return busy_; }

 private:
  void apply_state(const State& state);
  void start_sign_in();
  void on_signed_in(bool ok, const std::string& error);
  void sign_out();
  void set_busy(bool busy);

  Config config_;
  bool busy_ = false;

  Gtk::Entry user_entry_;
  Gtk::Entry password_entry_;
  Gtk::Button sign_out_btn_{"Sign _out", true};
  Gtk::Button sign_in_btn_{"_Sign in", true};
};

}  // namespace tv
