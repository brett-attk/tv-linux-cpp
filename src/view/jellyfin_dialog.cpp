#include "view/jellyfin_dialog.hpp"

#include "infra/log.hpp"

namespace tv {

JellyfinLoginDialog::JellyfinLoginDialog(Gtk::Window& parent, const JellyfinAuth& current)
    : Gtk::Dialog("Jellyfin Server", parent, true),
      current_(current),
      status_label_("", Gtk::ALIGN_START) {
  if (current_.signed_in()) {
    add_button("Sign _out", kSignOut);
  }
  add_button("_Cancel", Gtk::RESPONSE_CANCEL);
  sign_in_btn_ = add_button("_Sign in", kSignIn);
  set_default_response(kSignIn);
  set_default_size(460, -1);
  set_resizable(false);
  // Runs before Gtk::Dialog::run()'s own handler, so it can keep the dialog
  // open while signing in.
  signal_response().connect(sigc::mem_fun(*this, &JellyfinLoginDialog::on_response_early),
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
  server_combo_.append("Searching…");
  server_combo_.set_active(0);
  server_combo_.set_sensitive(false);
  server_combo_.signal_changed().connect(
      sigc::mem_fun(*this, &JellyfinLoginDialog::on_server_changed));
  scan_btn_.set_tooltip_text("Search the local network for Jellyfin servers");
  scan_btn_.signal_clicked().connect(sigc::mem_fun(*this, &JellyfinLoginDialog::start_discovery));
  add_row("Server:", server_combo_, &scan_btn_);

  url_entry_.set_placeholder_text("http://192.168.1.40:8096");
  url_entry_.set_text(current_.server_url);
  url_entry_.set_activates_default(true);
  add_row("Address:", url_entry_);

  user_entry_.set_text(current_.user_name);
  user_entry_.set_activates_default(true);
  add_row("Username:", user_entry_);

  password_entry_.set_visibility(false);
  password_entry_.set_input_purpose(Gtk::INPUT_PURPOSE_PASSWORD);
  password_entry_.set_activates_default(true);
  add_row("Password:", password_entry_);
  content->pack_start(*grid, Gtk::PACK_SHRINK);

  status_label_.set_ellipsize(Pango::ELLIPSIZE_END);
  status_label_.set_single_line_mode(true);
  if (current_.signed_in()) {
    set_status("Signed in as " + current_.user_name + " on " +
               (current_.server_name.empty() ? current_.server_url : current_.server_name) +
               ".");
  } else {
    set_status("Sign in to use your Jellyfin library for virtual channels.");
  }
  content->pack_start(status_label_, Gtk::PACK_SHRINK);

  show_all();
  if (current_.server_url.empty()) {
    url_entry_.grab_focus();
  } else {
    password_entry_.grab_focus();
  }
  start_discovery();
}

JellyfinLoginDialog::~JellyfinLoginDialog() { life_->end(); }

void JellyfinLoginDialog::set_status(const std::string& text, bool error) {
  status_label_.set_text(text);
  status_label_.set_tooltip_text(text);
  auto ctx = status_label_.get_style_context();
  if (error) {
    ctx->add_class("error");
  } else {
    ctx->remove_class("error");
  }
}

void JellyfinLoginDialog::set_busy(bool busy) {
  busy_ = busy;
  url_entry_.set_sensitive(!busy);
  user_entry_.set_sensitive(!busy);
  password_entry_.set_sensitive(!busy);
  if (sign_in_btn_) {
    sign_in_btn_->set_sensitive(!busy);
  }
}

void JellyfinLoginDialog::on_response_early(int response) {
  if (response != kSignIn) {
    return;
  }
  g_signal_stop_emission_by_name(gobj(), "response");  // stay open
  start_sign_in();
}

void JellyfinLoginDialog::start_discovery() {
  if (discovering_ || !life_->alive()) {
    return;
  }
  discovering_ = true;
  scan_btn_.set_sensitive(false);
  bg::run("jf-discover", [life = life_, this] {
    std::vector<JellyfinServer> servers;
    std::string error;
    try {
      servers = discover_jellyfin_servers();
    } catch (const std::exception& exc) {
      TV_LOG_WARN(log::kJellyfin, "Jellyfin discovery failed: {}", log::describe(exc));
      error = exc.what();
    }
    bg::post(life, [this, servers = std::move(servers), error]() mutable {
      on_discovered(std::move(servers), error);
    });
  });
}

void JellyfinLoginDialog::on_discovered(std::vector<JellyfinServer> servers,
                                        const std::string& error) {
  discovering_ = false;
  scan_btn_.set_sensitive(true);
  servers_ = std::move(servers);
  filling_ = true;
  server_combo_.remove_all();
  for (const auto& server : servers_) {
    server_combo_.append(server.label());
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

void JellyfinLoginDialog::on_server_changed() {
  if (filling_) {
    return;
  }
  const int index = server_combo_.get_active_row_number();
  if (index >= 0 && static_cast<size_t>(index) < servers_.size()) {
    url_entry_.set_text(servers_[static_cast<size_t>(index)].address);
  }
}

void JellyfinLoginDialog::start_sign_in() {
  if (busy_ || !life_->alive()) {
    return;
  }
  std::string server = url_entry_.get_text();
  const std::string user = user_entry_.get_text();
  std::string password = password_entry_.get_text();
  try {
    server = normalize_jellyfin_url(server);
  } catch (const JellyfinError& exc) {
    set_status(exc.what(), true);
    url_entry_.grab_focus();
    return;
  }
  if (user.empty()) {
    set_status("Enter your Jellyfin username.", true);
    user_entry_.grab_focus();
    return;
  }
  set_busy(true);
  set_status("Signing in…");
  bg::run("jf-sign-in", [life = life_, server, user, password = std::move(password),
                         device = current_.device_id, this]() mutable {
    std::optional<JellyfinAuth> auth;
    std::string error;
    try {
      auth = JellyfinClient::sign_in(server, user, password, device);
    } catch (const std::exception& exc) {
      error = exc.what();
      TV_LOG_WARN(log::kJellyfin, "Sign-in failed: {}", error);
    }
    password.assign(password.size(), '\0');
    bg::post(life, [this, auth = std::move(auth), error]() mutable {
      on_signed_in(std::move(auth), error);
    });
  });
}

void JellyfinLoginDialog::on_signed_in(std::optional<JellyfinAuth> auth,
                                       const std::string& error) {
  set_busy(false);
  if (!auth) {
    set_status(error, true);
    password_entry_.grab_focus();
    return;
  }
  password_entry_.set_text("");
  result_ = std::move(*auth);
  response(Gtk::RESPONSE_OK);
}

}  // namespace tv
