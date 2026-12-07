#include "view/connection_panel.hpp"

#include "infra/log.hpp"

#include <chrono>
#include <set>

namespace tv {
namespace {

std::string without_trailing_slash(std::string url) {
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }
  return url;
}

}  // namespace

ConnectionPanel::ConnectionPanel(std::string service, const std::string& placeholder,
                                 std::function<std::vector<Server>()> discover)
    : Gtk::Box(Gtk::ORIENTATION_VERTICAL, 8),
      service_(std::move(service)),
      header_("", Gtk::ALIGN_START),
      status_label_("", Gtk::ALIGN_START),
      discover_(std::move(discover)) {
  set_margin_top(12);
  set_margin_bottom(12);
  set_margin_start(12);
  set_margin_end(12);

  header_.set_ellipsize(Pango::ELLIPSIZE_END);
  header_.set_single_line_mode(true);
  pack_start(header_, Gtk::PACK_SHRINK);

  grid_.set_row_spacing(8);
  grid_.set_column_spacing(8);
  pack_start(grid_, Gtk::PACK_SHRINK);

  // Never let a long entry widen the window.
  for (auto* cell : server_combo_.get_cells()) {
    if (auto* text = dynamic_cast<Gtk::CellRendererText*>(cell)) {
      text->property_ellipsize() = Pango::ELLIPSIZE_END;
    }
  }
  server_combo_.signal_changed().connect(
      sigc::mem_fun(*this, &ConnectionPanel::on_server_changed));
  scan_btn_.set_tooltip_text("Search the local network for " + service_ + " servers");
  scan_btn_.signal_clicked().connect(sigc::mem_fun(*this, &ConnectionPanel::start_discovery));
  add_row("Server:", server_combo_, &scan_btn_);

  url_entry_.set_placeholder_text(placeholder);
}

ConnectionPanel::~ConnectionPanel() {
  // Never wait for network work here: workers finish on their own and their
  // results are dropped once life_ has ended.
  life_->end();
}

void ConnectionPanel::add_row(const std::string& label, Gtk::Widget& widget,
                              Gtk::Widget* extra) {
  auto* l = Gtk::manage(new Gtk::Label(label));
  l->set_xalign(0.0f);  // stays left when the column is widened by other tabs
  labels_.push_back(l);
  grid_.attach(*l, 0, row_, 1, 1);
  widget.set_hexpand(true);
  grid_.attach(widget, 1, row_, extra ? 1 : 2, 1);
  if (extra) {
    grid_.attach(*extra, 2, row_, 1, 1);
  }
  ++row_;
}

void ConnectionPanel::share_label_width(const Glib::RefPtr<Gtk::SizeGroup>& group) {
  for (auto* label : labels_) {
    group->add_widget(*label);
  }
}

void ConnectionPanel::finish_layout() {
  // One line, always: long messages end in "…" (full text in the tooltip) so
  // the window never changes size as the status changes.
  status_label_.set_line_wrap(false);
  status_label_.set_ellipsize(Pango::ELLIPSIZE_END);
  status_label_.set_single_line_mode(true);
  pack_start(status_label_, Gtk::PACK_SHRINK);

  buttons_.set_layout(Gtk::BUTTONBOX_END);
  buttons_.set_spacing(6);
  pack_end(buttons_, Gtk::PACK_SHRINK);
  refresh_servers();
}

void ConnectionPanel::set_header(const std::string& text) {
  header_.set_markup("<b>" + Glib::Markup::escape_text(text) + "</b>");
  header_.set_tooltip_text(text);
}

void ConnectionPanel::set_status(const std::string& text, bool error,
                                 const std::string& details) {
  status_label_.set_text(text);
  status_label_.set_tooltip_text(details.empty() ? text : details);
  auto ctx = status_label_.get_style_context();
  if (error) {
    ctx->add_class("error");
  } else {
    ctx->remove_class("error");
  }
}

void ConnectionPanel::activate() {
  if (activated_) {
    return;
  }
  activated_ = true;
  start_discovery();
}

void ConnectionPanel::start_discovery() {
  if (discovering_ || !life_->alive() || !discover_) {
    return;
  }
  discovering_ = true;
  scan_btn_.set_sensitive(false);
  refresh_servers();
  TV_LOG_DEBUG(log::kUi, "Scanning the network for {} servers", service_);
  bg::run("connection-scan", [life = life_, discover = discover_, service = service_, this] {
    std::vector<Server> found;
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    try {
      found = discover();
      TV_LOG_DEBUG(log::kUi, "{} scan found {} server(s) in {} ms", service, found.size(),
                   static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - started)
                                              .count()));
    } catch (const std::exception& exc) {
      TV_LOG_WARN(log::kUi, "{} discovery failed: {}", service, log::describe(exc));
      error = exc.what();
    }
    bg::post(life, [this, found = std::move(found), error]() mutable {
      on_discovered(std::move(found), error);
    });
  });
}

void ConnectionPanel::on_discovered(std::vector<Server> found, const std::string& error) {
  discovering_ = false;
  scanned_ = true;
  scan_btn_.set_sensitive(true);
  found_ = std::move(found);
  scan_error_ = error;
  refresh_servers();
}

void ConnectionPanel::refresh_servers() {
  listed_.clear();
  std::set<std::string> seen;
  for (auto server : servers_in_use()) {
    const auto key = without_trailing_slash(server.address);
    if (!seen.insert(key).second) {
      continue;
    }
    // Prefer the name the network gave, when the same server was found.
    for (const auto& f : found_) {
      if (without_trailing_slash(f.address) == key) {
        server.label = f.label;
        server.tooltip = f.tooltip;
      }
    }
    server.label += " (in use)";
    listed_.push_back(std::move(server));
  }
  for (const auto& server : found_) {
    if (seen.insert(without_trailing_slash(server.address)).second) {
      listed_.push_back(server);
    }
  }

  filling_ = true;
  server_combo_.remove_all();
  for (const auto& server : listed_) {
    server_combo_.append(server.label);
  }
  if (discovering_) {
    server_combo_.append("Searching…");
  } else if (listed_.empty()) {
    server_combo_.append(!scanned_            ? "Click Scan to search"
                         : scan_error_.empty() ? "No servers found"
                                               : "Network search failed");
  }
  server_combo_.set_active(0);
  server_combo_.set_sensitive(!listed_.empty());
  server_combo_.set_tooltip_text(
      listed_.empty() ? ""
                      : (listed_.front().tooltip.empty() ? listed_.front().label
                                                         : listed_.front().tooltip));
  filling_ = false;

  // Pre-fill the first server unless an address is already there.
  if (!listed_.empty() && url_entry_.get_text().empty() && !busy()) {
    url_entry_.set_text(listed_.front().address);
  }
}

void ConnectionPanel::on_server_changed() {
  if (filling_) {
    return;
  }
  const int index = server_combo_.get_active_row_number();
  if (index < 0 || static_cast<size_t>(index) >= listed_.size()) {
    return;
  }
  const auto& server = listed_[static_cast<size_t>(index)];
  server_combo_.set_tooltip_text(server.tooltip.empty() ? server.label : server.tooltip);
  if (!busy()) {
    url_entry_.set_text(server.address);
  }
}

}  // namespace tv
