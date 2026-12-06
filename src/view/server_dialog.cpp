#include "view/server_dialog.hpp"

#include "infra/log.hpp"

namespace tv {

ServerLoginDialog::ServerLoginDialog(Gtk::Window& parent, Config config)
    : Gtk::Dialog(config.service + " Server", parent, true),
      config_(std::move(config)),
      status_label_("", Gtk::ALIGN_START) {
  if (config_.signed_in) {
    add_button("Sign _out", kSignOut);
  }
  add_button("_Cancel", Gtk::RESPONSE_CANCEL);
  sign_in_btn_ = add_button("_Sign in", kSignIn);
  set_default_response(kSignIn);
  set_default_size(460, -1);
  set_resizable(false);
  // Runs before Gtk::Dialog::run()'s own handler, so it can keep the dialog
  // open while signing in.
  signal_response().connect(sigc::mem_fun(*this, &ServerLoginDialog::on_response_early),
                            false);
  signal_hide().connect([this] { life_->end(); });

  auto* content = get_content_area();
  content->set_spacing(8);
  content->set_margin_top(12);
  content->set_margin_bottom(12);
  content->set_margin_start(12);
  content->set_margin_end(12);

  auto* grid = Gtk::manage(new Gtk::Grid());
  grid->set_row_spacing(8);
  grid->set_column_spacing(8);
  int row = 0;
  auto add_row = [&](const char* label, Gtk::Widget& widget, Gtk::Widget* extra = nullptr) {
    auto* l = Gtk::manage(new Gtk::Label(label, Gtk::ALIGN_START));
    grid->attach(*l, 0, row, 1, 1);
    widget.set_hexpand(true);
    grid->attach(widget, 1, row, extra ? 1 : 2, 1);
    if (extra) {
      grid->attach(*extra, 2, row, 1, 1);
    }
    ++row;
  };

  for (auto* cell : server_combo_.get_cells()) {
    if (auto* text = dynamic_cast<Gtk::CellRendererText*>(cell)) {
      text->property_ellipsize() = Pango::ELLIPSIZE_END;
    }
  }
  if (config_.discover) {
    server_combo_.append("Searching…");
    server_combo_.set_active(0);
    server_combo_.set_sensitive(false);
    server_combo_.signal_changed().connect(
        sigc::mem_fun(*this, &ServerLoginDialog::on_server_changed));
    scan_btn_.set_tooltip_text("Search the local network for " + config_.service + " servers");
    scan_btn_.signal_clicked().connect(sigc::mem_fun(*this, &ServerLoginDialog::start_discovery));
    add_row("Server:", server_combo_, &scan_btn_);
  }

  url_entry_.set_placeholder_text(config_.placeholder);
  url_entry_.set_text(config_.server_url);
  url_entry_.set_activates_default(true);
  add_row("Address:", url_entry_);

  user_entry_.set_text(config_.user_name);
  user_entry_.set_activates_default(true);
  add_row("Username:", user_entry_);

  password_entry_.set_visibility(false);
  password_entry_.set_input_purpose(Gtk::INPUT_PURPOSE_PASSWORD);
  password_entry_.set_activates_default(true);
  add_row("Password:", password_entry_);
  content->pack_start(*grid, Gtk::PACK_SHRINK);

  status_label_.set_ellipsize(Pango::ELLIPSIZE_END);
  status_label_.set_single_line_mode(true);
  if (config_.signed_in) {
    set_status("Signed in as " + config_.user_name + " on " +
               (config_.server_name.empty() ? config_.server_url : config_.server_name) + ".");
  } else {
    set_status(config_.purpose);
  }
  content->pack_start(status_label_, Gtk::PACK_SHRINK);

  show_all();
  if (config_.server_url.empty()) {
    url_entry_.grab_focus();
  } else {
    password_entry_.grab_focus();
  }
  if (config_.discover) {
    start_discovery();
  }
}

ServerLoginDialog::~ServerLoginDialog() { life_->end(); }

void ServerLoginDialog::set_status(const std::string& text, bool error) {
  status_label_.set_text(text);
  status_label_.set_tooltip_text(text);
  auto ctx = status_label_.get_style_context();
  if (error) {
    ctx->add_class("error");
  } else {
    ctx->remove_class("error");
  }
}

void ServerLoginDialog::set_busy(bool busy) {
  busy_ = busy;
  url_entry_.set_sensitive(!busy);
  user_entry_.set_sensitive(!busy);
  password_entry_.set_sensitive(!busy);
  if (sign_in_btn_) {
    sign_in_btn_->set_sensitive(!busy);
  }
}

void ServerLoginDialog::on_response_early(int response) {
  if (response != kSignIn) {
    return;
  }
  g_signal_stop_emission_by_name(gobj(), "response");  // stay open
  start_sign_in();
}

void ServerLoginDialog::start_discovery() {
  if (discovering_ || !life_->alive() || !config_.discover) {
    return;
  }
  discovering_ = true;
  scan_btn_.set_sensitive(false);
  bg::run("server-discover", [life = life_, discover = config_.discover,
                              service = config_.service, this] {
    std::vector<Server> servers;
    std::string error;
    try {
      servers = discover();
    } catch (const std::exception& exc) {
      TV_LOG_WARN(log::kUi, "{} discovery failed: {}", service, log::describe(exc));
      error = exc.what();
    }
    bg::post(life, [this, servers = std::move(servers), error]() mutable {
      on_discovered(std::move(servers), error);
    });
  });
}

void ServerLoginDialog::on_discovered(std::vector<Server> servers, const std::string& error) {
  discovering_ = false;
  scan_btn_.set_sensitive(true);
  servers_ = std::move(servers);
  filling_ = true;
  server_combo_.remove_all();
  for (const auto& server : servers_) {
    server_combo_.append(server.label);
  }
  if (servers_.empty()) {
    server_combo_.append(error.empty() ? "No servers found" : "Network search failed");
  }
  server_combo_.set_active(0);
  server_combo_.set_sensitive(!servers_.empty());
  filling_ = false;
  if (!servers_.empty() && url_entry_.get_text().empty()) {
    url_entry_.set_text(servers_.front().address);
  }
}

void ServerLoginDialog::on_server_changed() {
  if (filling_) {
    return;
  }
  const int index = server_combo_.get_active_row_number();
  if (index >= 0 && static_cast<size_t>(index) < servers_.size()) {
    url_entry_.set_text(servers_[static_cast<size_t>(index)].address);
  }
}

void ServerLoginDialog::start_sign_in() {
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

void ServerLoginDialog::on_signed_in(bool ok, const std::string& error) {
  set_busy(false);
  if (!ok) {
    set_status(error, true);
    password_entry_.grab_focus();
    return;
  }
  password_entry_.set_text("");
  response(Gtk::RESPONSE_OK);
}

}  // namespace tv
