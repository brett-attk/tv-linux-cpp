#include "view/import_dialog.hpp"

#include "infra/background.hpp"
#include "infra/log.hpp"
#include "model/hdhr_guide.hpp"

#include <algorithm>

namespace tv {

HdhrImportDialog::HdhrImportDialog(
    Gtk::Window& parent, const std::vector<std::string>& existing_urls,
    std::map<std::string, bool> guide_consent)
    : Gtk::Dialog("Import from HDHomeRun", parent, true),
      guide_consent_(std::move(guide_consent)),
      status_label_("", Gtk::ALIGN_START) {
  add_button("_Cancel", Gtk::RESPONSE_CANCEL);
  ok_btn_ = add_button("Add selected", Gtk::RESPONSE_OK);
  set_default_size(480, 520);
  set_default_response(Gtk::RESPONSE_OK);

  for (const auto& url : existing_urls) {
    if (!url.empty()) {
      existing_urls_.insert(url);
    }
  }
  signal_hide().connect(sigc::mem_fun(*this, &HdhrImportDialog::on_destroyed));

  auto* content = get_content_area();
  content->set_spacing(8);
  content->set_margin_top(12);
  content->set_margin_bottom(12);
  content->set_margin_start(12);
  content->set_margin_end(12);

  // Label column shared by the two rows so the fields line up.
  auto label_width = Gtk::SizeGroup::create(Gtk::SIZE_GROUP_HORIZONTAL);

  auto* device_row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
  auto* device_label = Gtk::manage(new Gtk::Label("Devices:", Gtk::ALIGN_START));
  label_width->add_widget(*device_label);
  device_combo_.set_hexpand(true);
  // Never let a long entry widen the dialog.
  for (auto* cell : device_combo_.get_cells()) {
    if (auto* text = dynamic_cast<Gtk::CellRendererText*>(cell)) {
      text->property_ellipsize() = Pango::ELLIPSIZE_END;
    }
  }
  device_combo_.append("Click Scan to search");
  device_combo_.set_active(0);
  device_combo_.set_sensitive(false);
  device_combo_.signal_changed().connect(
      sigc::mem_fun(*this, &HdhrImportDialog::on_device_changed));
  scan_btn_.set_tooltip_text("Search the local network for HDHomeRun devices");
  scan_btn_.signal_clicked().connect(
      sigc::mem_fun(*this, &HdhrImportDialog::start_discovery));
  device_row->pack_start(*device_label, Gtk::PACK_SHRINK);
  device_row->pack_start(device_combo_, Gtk::PACK_EXPAND_WIDGET);
  device_row->pack_start(scan_btn_, Gtk::PACK_SHRINK);
  content->pack_start(*device_row, Gtk::PACK_SHRINK);

  auto* url_row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
  auto* url_label = Gtk::manage(new Gtk::Label("Device URL:", Gtk::ALIGN_START));
  label_width->add_widget(*url_label);
  url_entry_.set_placeholder_text("http://192.168.1.27 or hdhomerun.local");
  url_entry_.set_hexpand(true);
  url_entry_.set_activates_default(false);
  url_entry_.signal_activate().connect(
      sigc::mem_fun(*this, &HdhrImportDialog::on_fetch_clicked));
  fetch_btn_.signal_clicked().connect(
      sigc::mem_fun(*this, &HdhrImportDialog::on_fetch_clicked));
  url_row->pack_start(*url_label, Gtk::PACK_SHRINK);
  url_row->pack_start(url_entry_, Gtk::PACK_EXPAND_WIDGET);
  url_row->pack_start(fetch_btn_, Gtk::PACK_SHRINK);
  content->pack_start(*url_row, Gtk::PACK_SHRINK);

  // One line, always: long messages are cut off with "…" (full text in the
  // tooltip) so the dialog never changes size as the status changes.
  status_label_.set_line_wrap(false);
  status_label_.set_ellipsize(Pango::ELLIPSIZE_END);
  status_label_.set_single_line_mode(true);
  set_status("Click Scan or enter the device address, then Fetch.");
  content->pack_start(status_label_, Gtk::PACK_SHRINK);

  auto* select_row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
  select_all_btn_.signal_clicked().connect([this] { set_all_checks(true); });
  select_none_btn_.signal_clicked().connect([this] { set_all_checks(false); });
  select_all_btn_.set_sensitive(false);
  select_none_btn_.set_sensitive(false);
  select_row->pack_start(select_all_btn_, Gtk::PACK_SHRINK);
  select_row->pack_start(select_none_btn_, Gtk::PACK_SHRINK);
  content->pack_start(*select_row, Gtk::PACK_SHRINK);

  auto* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
  scrolled->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
  scrolled->set_shadow_type(Gtk::SHADOW_IN);
  scrolled->set_vexpand(true);
  scrolled->set_min_content_height(300);

  list_box_.set_selection_mode(Gtk::SELECTION_NONE);
  scrolled->add(list_box_);
  content->pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);

  // Opt-in: the online guide needs the tuner's ID (see show_share_info()).
  auto* share_row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
  auto* share_label = Gtk::manage(
      new Gtk::Label("Share this tuner's device ID to get the TV guide", Gtk::ALIGN_START));
  share_label->set_ellipsize(Pango::ELLIPSIZE_END);
  share_info_btn_.set_image_from_icon_name("dialog-information-symbolic",
                                           Gtk::ICON_SIZE_BUTTON);
  share_info_btn_.set_relief(Gtk::RELIEF_NONE);
  share_info_btn_.set_valign(Gtk::ALIGN_CENTER);
  share_info_btn_.set_tooltip_text("Why is this needed?");
  share_info_btn_.signal_clicked().connect(
      sigc::mem_fun(*this, &HdhrImportDialog::show_share_info));
  share_switch_.set_active(false);
  share_switch_.set_valign(Gtk::ALIGN_CENTER);
  // Colours come from the desktop theme. Hide only the switch's I/O marks:
  // themes like Yaru blank them with `color: transparent`, but where the
  // switch-on/off icons fail to load GTK draws red "missing image" boxes,
  // which that rule cannot hide.
  auto switch_css = Gtk::CssProvider::create();
  switch_css->load_from_data("switch image { -gtk-icon-transform: scale(0); }");
  share_switch_.get_style_context()->add_provider(switch_css,
                                                  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  share_switch_.set_tooltip_text(
      "Send this tuner's guide code to SiliconDust (api.hdhomerun.com) to download "
      "TV listings for its channels");
  share_switch_.property_active().signal_changed().connect(
      [this] { update_ok_sensitivity(); });
  share_row->pack_start(*share_label, Gtk::PACK_SHRINK);
  share_row->pack_start(share_info_btn_, Gtk::PACK_SHRINK);
  share_row->pack_end(share_switch_, Gtk::PACK_SHRINK);
  content->pack_start(*share_row, Gtk::PACK_SHRINK);

  show_all();
  update_ok_sensitivity();
}

HdhrImportDialog::~HdhrImportDialog() {
  // Never wait for network work here (that would freeze the UI, and video,
  // for up to the request timeout): workers finish on their own and their
  // results are dropped once life_ has ended.
  life_->end();
}

void HdhrImportDialog::start_discovery() {
  if (discovering_ || !life_->alive()) {
    return;
  }
  discovering_ = true;
  scan_btn_.set_sensitive(false);
  filling_combo_ = true;
  devices_.clear();
  device_combo_.remove_all();
  device_combo_.append("Searching…");
  device_combo_.set_tooltip_text("");
  device_combo_.set_active(0);
  device_combo_.set_sensitive(false);
  filling_combo_ = false;
  if (!fetching_) {
    set_status("Searching for HDHomeRun devices…");
  }

  bg::run("hdhr-discover", [life = life_, this] {
    std::vector<HdhrDevice> devices;
    std::string error;
    try {
      devices = discover_devices();
      enrich_devices(devices);
    } catch (const std::exception& exc) {
      TV_LOG_WARN(log::kHdhr, "HDHomeRun discovery failed: {}",
                  log::describe(exc));
      error = exc.what();
    }
    bg::post(life, [this, devices = std::move(devices), error]() mutable {
      on_discovery_done(std::move(devices), error);
    });
  });
}

void HdhrImportDialog::on_discovery_done(std::vector<HdhrDevice> devices,
                                         const std::string& error) {
  discovering_ = false;
  scan_btn_.set_sensitive(true);
  devices_ = std::move(devices);

  filling_combo_ = true;
  device_combo_.remove_all();
  for (const auto& device : devices_) {
    device_combo_.append(device.short_label());
  }
  if (devices_.empty()) {
    device_combo_.append("No devices found");
  }
  device_combo_.set_active(0);
  device_combo_.set_sensitive(!devices_.empty());
  device_combo_.set_tooltip_text(devices_.empty() ? "" : devices_.front().label());
  filling_combo_ = false;

  // Pre-fill the first device unless the user already typed an address.
  if (!devices_.empty() && url_entry_.get_text().empty()) {
    url_entry_.set_text(devices_.front().base_url);
  }
  if (fetching_) {
    return;  // keep the fetch status visible
  }
  // Kept to one short line so the dialog does not change height.
  if (!devices_.empty()) {
    set_status("Found " + std::to_string(devices_.size()) +
                           " device(s). Click Fetch.");
  } else if (!error.empty()) {
    set_status("Network search failed. Enter the address.");
  } else {
    set_status("No devices found. Enter the address.");
  }
}

void HdhrImportDialog::on_device_changed() {
  if (filling_combo_) {
    return;
  }
  const int index = device_combo_.get_active_row_number();
  if (index < 0 || static_cast<size_t>(index) >= devices_.size()) {
    return;
  }
  const auto& device = devices_[static_cast<size_t>(index)];
  device_combo_.set_tooltip_text(device.label());
  url_entry_.set_text(device.base_url);
}

void HdhrImportDialog::on_destroyed() { life_->end(); }

void HdhrImportDialog::on_fetch_clicked() {
  if (fetching_ || !life_->alive()) {
    return;
  }
  const std::string url = url_entry_.get_text();
  if (url.empty()) {
    set_status("Enter an HDHomeRun device URL or IP address.");
    return;
  }

  fetching_ = true;
  fetch_btn_.set_sensitive(false);
  url_entry_.set_sensitive(false);
  set_status("Fetching lineup…");
  clear_list();
  device_base_.reset();
  update_ok_sensitivity();

  TV_LOG_DEBUG(log::kHdhr, "Import: fetching lineup from '{}'", url);
  bg::run("hdhr-fetch", [life = life_, url, this] {
    try {
      auto channels = fetch_lineup(url);
      bg::post(life, [this, channels = std::move(channels)] { on_fetch_ok(channels); });
    } catch (const HdhrError& exc) {
      TV_LOG_ERROR(log::kHdhr, "HDHomeRun import failed: {}", exc.what());
      bg::post(life, [this, message = std::string(exc.what())] {
        on_fetch_failed(message);
      });
    } catch (const std::exception& exc) {
      TV_LOG_ERROR(log::kHdhr, "Unexpected HDHomeRun import failure: {}",
                   log::describe(exc));
      bg::post(life, [this, message = std::string("Unexpected error: ") + exc.what()] {
        on_fetch_failed(message);
      });
    }
  });
}

void HdhrImportDialog::set_status(const std::string& text,
                                  const std::string& details) {
  status_label_.set_text(text);
  status_label_.set_tooltip_text(details.empty() ? text : details);
}

void HdhrImportDialog::on_fetch_failed(const std::string& message) {
  fetching_ = false;
  fetch_btn_.set_sensitive(true);
  url_entry_.set_sensitive(true);
  set_status("Fetch failed: " + message,
             message + "\nDetails: " + log::file_path().string());
  select_all_btn_.set_sensitive(false);
  select_none_btn_.set_sensitive(false);
  update_ok_sensitivity();
}

void HdhrImportDialog::on_fetch_ok(const std::vector<HdhrChannel>& channels) {
  fetching_ = false;
  fetch_btn_.set_sensitive(true);
  url_entry_.set_sensitive(true);
  channels_ = channels;
  device_base_.reset();
  for (const auto& channel : channels_) {
    if (auto ref = parse_stream_url(channel.url)) {
      device_base_ = ref->device_base;
      break;
    }
  }
  // Show the answer already given for this tuner; otherwise keep the toggle.
  if (device_base_ && guide_consent_.count(*device_base_)) {
    share_switch_.set_active(guide_consent_.at(*device_base_));
  }
  populate_list();
  const int already = static_cast<int>(std::count_if(
      channels_.begin(), channels_.end(),
      [this](const HdhrChannel& c) { return existing_urls_.count(c.url) > 0; }));
  std::string status =
      "Found " + std::to_string(channels_.size()) + " channel(s)";
  if (already) {
    status += " (" + std::to_string(already) + " already in your list).";
  } else {
    status += ".";
  }
  set_status(status);
  select_all_btn_.set_sensitive(true);
  select_none_btn_.set_sensitive(true);
  update_ok_sensitivity();
}

void HdhrImportDialog::clear_list() {
  channels_.clear();
  checks_.clear();
  for (auto* child : list_box_.get_children()) {
    list_box_.remove(*child);
  }
}

void HdhrImportDialog::populate_list() {
  checks_.clear();
  for (auto* child : list_box_.get_children()) {
    list_box_.remove(*child);
  }

  for (const auto& channel : channels_) {
    auto* row = Gtk::manage(new Gtk::ListBoxRow());
    row->set_activatable(false);
    auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 8));
    box->set_margin_start(8);
    box->set_margin_end(8);
    box->set_margin_top(4);
    box->set_margin_bottom(4);

    auto* check = Gtk::manage(new Gtk::CheckButton());
    const bool already = existing_urls_.count(channel.url) > 0;
    if (already) {
      check->set_active(true);
      check->set_sensitive(false);
      check->set_tooltip_text("Already in your channel list");
    } else {
      check->set_active(false);
      check->signal_toggled().connect([this] { update_ok_sensitivity(); });
    }

    auto* label =
        Gtk::manage(new Gtk::Label(channel.display_name(), Gtk::ALIGN_START));
    label->set_ellipsize(Pango::ELLIPSIZE_END);
    label->set_hexpand(true);
    if (already) {
      label->set_text(channel.display_name() + "  — already added");
    }

    box->pack_start(*check, Gtk::PACK_SHRINK);
    box->pack_start(*label, Gtk::PACK_EXPAND_WIDGET);
    row->add(*box);
    list_box_.append(*row);
    checks_.push_back(check);
  }
  list_box_.show_all();
}

void HdhrImportDialog::set_all_checks(bool active) {
  for (auto* check : checks_) {
    if (check->get_sensitive()) {
      check->set_active(active);
    }
  }
  update_ok_sensitivity();
}

bool HdhrImportDialog::saved_consent() const {
  if (!device_base_) {
    return false;
  }
  const auto it = guide_consent_.find(*device_base_);
  return it != guide_consent_.end() && it->second;
}

void HdhrImportDialog::update_ok_sensitivity() {
  if (!ok_btn_) {
    return;
  }
  const bool adding = !get_selected_channels().empty();
  // A tuner already imported can still have its answer changed here.
  const bool consent_changed = device_base_ && share_device_id() != saved_consent();
  ok_btn_->set_label(adding || !consent_changed ? "Add selected" : "Save");
  ok_btn_->set_sensitive(adding || consent_changed);
}

void HdhrImportDialog::show_share_info() {
  Gtk::MessageDialog info(*this, "Why share the device ID?", false, Gtk::MESSAGE_INFO,
                          Gtk::BUTTONS_CLOSE, true);
  info.set_secondary_text(
      "HDHomeRun tuners don't store TV listings. To show what's on, this app reads "
      "the tuner's guide code (its DeviceAuth, which identifies your tuner) and sends "
      "it to SiliconDust's guide service at api.hdhomerun.com. SiliconDust uses it to "
      "look up the lineup for your tuner and area, and will see your internet address "
      "like any website does. Nothing else is sent, and the code is never saved.\n\n"
      "If you leave this off, live TV still plays and signal levels still work, but "
      "for this tuner's channels you won't get:\n"
      "  •  what's on now and next in the channel list\n"
      "  •  show details (episode title, synopsis) in tooltips and the playback bar\n"
      "  •  listings in the TV Guide window\n\n"
      "You can change this later: choose Import from HDHomeRun again, fetch this "
      "tuner's lineup and flip the switch.");
  info.run();
}

std::vector<HdhrChannel> HdhrImportDialog::get_selected_channels() const {
  std::vector<HdhrChannel> selected;
  for (size_t i = 0; i < channels_.size() && i < checks_.size(); ++i) {
    if (existing_urls_.count(channels_[i].url)) {
      continue;
    }
    if (checks_[i]->get_active()) {
      selected.push_back(channels_[i]);
    }
  }
  return selected;
}

}  // namespace tv
