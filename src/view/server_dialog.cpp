#include "view/server_dialog.hpp"

#include "infra/log.hpp"

namespace tv {

ServerLoginPanel::ServerLoginPanel(Config config)
    : ConnectionPanel(config.service, config.placeholder, config.discover),
      config_(std::move(config)) {
  url_entry_.set_text(config_.state.server_url);
  url_entry_.signal_activate().connect(sigc::mem_fun(*this, &ServerLoginPanel::start_sign_in));
  add_row("Address:", url_entry_);

  user_entry_.set_text(config_.state.user_name);
  user_entry_.signal_activate().connect(sigc::mem_fun(*this, &ServerLoginPanel::start_sign_in));
  add_row("Username:", user_entry_);

  password_entry_.set_visibility(false);
  password_entry_.set_input_purpose(Gtk::INPUT_PURPOSE_PASSWORD);
  password_entry_.signal_activate().connect(
      sigc::mem_fun(*this, &ServerLoginPanel::start_sign_in));
  add_row("Password:", password_entry_);

  sign_out_btn_.set_tooltip_text("Forget the saved " + config_.service + " sign-in");
  sign_out_btn_.signal_clicked().connect(sigc::mem_fun(*this, &ServerLoginPanel::sign_out));
  sign_out_btn_.set_no_show_all(true);
  sign_in_btn_.signal_clicked().connect(sigc::mem_fun(*this, &ServerLoginPanel::start_sign_in));
  sign_in_btn_.get_style_context()->add_class("suggested-action");
  buttons_.pack_start(sign_out_btn_, Gtk::PACK_SHRINK);
  buttons_.pack_start(sign_in_btn_, Gtk::PACK_SHRINK);

  finish_layout();
  apply_state(config_.state);
}

std::vector<ConnectionPanel::Server> ServerLoginPanel::servers_in_use() const {
  if (!config_.state.signed_in || config_.state.server_url.empty()) {
    return {};
  }
  const auto& s = config_.state;
  return {{s.server_name.empty() ? s.server_url : s.server_name + " · " + s.server_url,
           s.server_url, ""}};
}

void ServerLoginPanel::apply_state(const State& state) {
  config_.state = state;
  if (state.signed_in) {
    set_header("Signed in as " + state.user_name + " on " +
               (state.server_name.empty() ? state.server_url : state.server_name));
    set_status("Sign in again to switch servers or accounts.");
  } else {
    set_header("Not connected");
    set_status(config_.purpose);
  }
  sign_out_btn_.set_visible(state.signed_in);
  refresh_servers();
}

void ServerLoginPanel::set_busy(bool busy) {
  busy_ = busy;
  url_entry_.set_sensitive(!busy);
  user_entry_.set_sensitive(!busy);
  password_entry_.set_sensitive(!busy);
  sign_in_btn_.set_sensitive(!busy);
  sign_out_btn_.set_sensitive(!busy);
}

void ServerLoginPanel::start_sign_in() {
  if (busy_ || !life_->alive()) {
    return;
  }
  std::string server = url_entry_.get_text();
  const std::string user = user_entry_.get_text();
  std::string password = password_entry_.get_text();
  try {
    if (config_.normalize) {
      server = config_.normalize(server);
    }
  } catch (const std::exception& exc) {
    set_status(exc.what(), true);
    url_entry_.grab_focus();
    return;
  }
  if (user.empty()) {
    set_status("Enter your " + config_.service + " username.", true);
    user_entry_.grab_focus();
    return;
  }
  set_busy(true);
  set_status("Signing in…");
  bg::run("server-sign-in", [life = life_, sign_in = config_.sign_in, service = config_.service,
                             server, user, password = std::move(password), this]() mutable {
    bool ok = false;
    std::string error;
    try {
      sign_in(server, user, password);
      ok = true;
    } catch (const std::exception& exc) {
      error = exc.what();
      TV_LOG_WARN(log::kUi, "{} sign-in failed: {}", service, error);
    }
    password.assign(password.size(), '\0');
    bg::post(life, [this, ok, error] { on_signed_in(ok, error); });
  });
}

void ServerLoginPanel::on_signed_in(bool ok, const std::string& error) {
  set_busy(false);
  if (!ok) {
    set_status(error, true);
    password_entry_.grab_focus();
    return;
  }
  password_entry_.set_text("");
  if (config_.on_signed_in) {
    apply_state(config_.on_signed_in());
  }
  set_status("Signed in. You can close this window.");
}

void ServerLoginPanel::sign_out() {
  if (busy_ || !config_.on_sign_out) {
    return;
  }
  apply_state(config_.on_sign_out());
  set_status("Signed out of " + config_.service + ".");
}

}  // namespace tv
