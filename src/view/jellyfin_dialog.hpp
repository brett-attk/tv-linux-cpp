#pragma once

#include "infra/background.hpp"
#include "model/jellyfin.hpp"

#include <optional>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

/**
 * Settings → Jellyfin Server…: find a server on the LAN (or type its
 * address) and sign in with a username and password. Only the access token
 * from a successful sign-in leaves this dialog; the password does not.
 *
 * run() returns RESPONSE_OK after a successful sign-in (see result()),
 * kSignOut if the user chose to sign out, or a cancel response.
 */
class JellyfinLoginDialog : public Gtk::Dialog {
 public:
  static constexpr int kSignOut = 1;

  JellyfinLoginDialog(Gtk::Window& parent, const JellyfinAuth& current);
  ~JellyfinLoginDialog() override;

  const JellyfinAuth& result() const { return result_; }

 private:
  static constexpr int kSignIn = 2;

  void on_response_early(int response);
  void start_discovery();
  void on_discovered(std::vector<JellyfinServer> servers, const std::string& error);
  void on_server_changed();
  void start_sign_in();
  void on_signed_in(std::optional<JellyfinAuth> auth, const std::string& error);
  void set_busy(bool busy);
  void set_status(const std::string& text, bool error = false);

  JellyfinAuth current_;
  JellyfinAuth result_;
  std::vector<JellyfinServer> servers_;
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
