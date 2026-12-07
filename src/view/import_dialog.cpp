#include "view/import_dialog.hpp"

#include "infra/background.hpp"
#include "infra/log.hpp"
#include "model/hdhr_discover.hpp"
#include "model/hdhr_guide.hpp"

#include <algorithm>

namespace tv {
namespace {

std::vector<ConnectionPanel::Server> discover_tuners() {
  auto devices = discover_devices();
  enrich_devices(devices);
  std::vector<ConnectionPanel::Server> out;
  for (const auto& device : devices) {
    out.push_back({device.short_label(), device.base_url, device.label()});
  }
  return out;
}

std::string host_of(const std::string& base_url) {
  const auto scheme = base_url.find("://");
  return scheme == std::string::npos ? base_url : base_url.substr(scheme + 3);
}

}  // namespace

HdhrPanel::HdhrPanel(Config config)
    : ConnectionPanel("HDHomeRun", "http://192.168.1.27 or hdhomerun.local",
                      config.discover ? config.discover : discover_tuners),
      config_(std::move(config)) {
  for (const auto& url : config_.existing_urls) {
    if (!url.empty()) {
      existing_urls_.insert(url);
    }
  }

  url_entry_.signal_activate().connect(sigc::mem_fun(*this, &HdhrPanel::on_fetch_clicked));
  fetch_btn_.set_tooltip_text("Read the channel list from this tuner");
  fetch_btn_.signal_clicked().connect(sigc::mem_fun(*this, &HdhrPanel::on_fetch_clicked));
  add_row("Address:", url_entry_, &fetch_btn_);

  auto* select_row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
  select_all_btn_.signal_clicked().connect([this] { set_all_checks(true); });
  select_none_btn_.signal_clicked().connect([this] { set_all_checks(false); });
  select_all_btn_.set_sensitive(false);
  select_none_btn_.set_sensitive(false);
  select_row->pack_start(select_all_btn_, Gtk::PACK_SHRINK);
  select_row->pack_start(select_none_btn_, Gtk::PACK_SHRINK);
  pack_start(*select_row, Gtk::PACK_SHRINK);

  auto* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
  scrolled->set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
  scrolled->set_shadow_type(Gtk::SHADOW_IN);
  scrolled->set_vexpand(true);
  scrolled->set_min_content_height(240);
  list_box_.set_selection_mode(Gtk::SELECTION_NONE);
  scrolled->add(list_box_);
  pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);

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
  share_info_btn_.signal_clicked().connect(sigc::mem_fun(*this, &HdhrPanel::show_share_info));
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
  share_switch_.property_active().signal_changed().connect([this] { update_add_button(); });
  share_row->pack_start(*share_label, Gtk::PACK_SHRINK);
  share_row->pack_start(share_info_btn_, Gtk::PACK_SHRINK);
  share_row->pack_end(share_switch_, Gtk::PACK_SHRINK);
  pack_start(*share_row, Gtk::PACK_SHRINK);

  add_btn_.get_style_context()->add_class("suggested-action");
  add_btn_.signal_clicked().connect(sigc::mem_fun(*this, &HdhrPanel::on_add_clicked));
  buttons_.pack_start(add_btn_, Gtk::PACK_SHRINK);

  finish_layout();
  update_header();
  set_status("Pick a tuner or enter its address, then Fetch lineup.");
  update_add_button();
}

std::set<std::string> HdhrPanel::devices_in_use() const {
  std::set<std::string> out;
  for (const auto& url : existing_urls_) {
    if (auto ref = parse_stream_url(url)) {
      out.insert(ref->device_base);
    }
  }
  return out;
}

std::vector<ConnectionPanel::Server> HdhrPanel::servers_in_use() const {
  std::vector<Server> out;
  for (const auto& device : devices_in_use()) {
    out.push_back({host_of(device), device, ""});
  }
  return out;
}

void HdhrPanel::update_header() {
  const auto devices = devices_in_use();
  if (devices.empty()) {
    set_header("No tuners added yet");
    return;
  }
  std::string hosts;
  for (const auto& device : devices) {
    hosts += (hosts.empty() ? "" : ", ") + host_of(device);
  }
  set_header(std::to_string(devices.size()) + (devices.size() == 1 ? " tuner" : " tuners") +
             " in use: " + hosts);
}

void HdhrPanel::on_fetch_clicked() {
  if (fetching_ || !life_->alive()) {
    return;
  }
  const std::string url = url_entry_.get_text();
  if (url.empty()) {
    set_status("Enter an HDHomeRun device URL or IP address.", true);
    return;
  }

  fetching_ = true;
  fetch_btn_.set_sensitive(false);
  url_entry_.set_sensitive(false);
  set_status("Fetching lineup…");
  clear_list();
  device_base_.reset();
  update_add_button();

  auto fetch = config_.fetch_lineup ? config_.fetch_lineup
                                    : [](const std::string& u) { return fetch_lineup(u); };
  bg::run("hdhr-fetch", [life = life_, url, fetch, this] {
    try {
      auto channels = fetch(url);
      bg::post(life, [this, channels = std::move(channels)]() mutable {
        on_fetch_ok(std::move(channels));
      });
    } catch (const HdhrError& exc) {
      TV_LOG_ERROR(log::kHdhr, "HDHomeRun lineup fetch failed: {}", exc.what());
      bg::post(life, [this, message = std::string(exc.what())] { on_fetch_failed(message); });
    } catch (const std::exception& exc) {
      TV_LOG_ERROR(log::kHdhr, "Unexpected HDHomeRun lineup failure: {}", log::describe(exc));
      bg::post(life, [this, message = std::string("Unexpected error: ") + exc.what()] {
        on_fetch_failed(message);
      });
    }
  });
}

void HdhrPanel::on_fetch_failed(const std::string& message) {
  fetching_ = false;
  fetch_btn_.set_sensitive(true);
  url_entry_.set_sensitive(true);
  set_status("Fetch failed: " + message, true,
             message + "\nDetails: " + log::file_path().string());
  select_all_btn_.set_sensitive(false);
  select_none_btn_.set_sensitive(false);
  update_add_button();
}

void HdhrPanel::on_fetch_ok(std::vector<HdhrChannel> channels) {
  fetching_ = false;
  fetch_btn_.set_sensitive(true);
  url_entry_.set_sensitive(true);
  channels_ = std::move(channels);
  device_base_.reset();
  for (const auto& channel : channels_) {
    if (auto ref = parse_stream_url(channel.url)) {
      device_base_ = ref->device_base;
      break;
    }
  }
  // Show the answer already given for this tuner; otherwise keep the toggle.
  if (device_base_ && config_.guide_consent.count(*device_base_)) {
    share_switch_.set_active(config_.guide_consent.at(*device_base_));
  }
  populate_list();
  const int already = static_cast<int>(std::count_if(
      channels_.begin(), channels_.end(),
      [this](const HdhrChannel& c) { return existing_urls_.count(c.url) > 0; }));
  TV_LOG_DEBUG(log::kUi, "HDHomeRun tab: {} channel(s) from {}, {} already in the list",
               channels_.size(), device_base_ ? *device_base_ : std::string("?"), already);
  std::string status = "Found " + std::to_string(channels_.size()) + " channel(s)";
  status += already ? " (" + std::to_string(already) + " already in your list)." : ".";
  set_status(status);
  select_all_btn_.set_sensitive(true);
  select_none_btn_.set_sensitive(true);
  update_add_button();
}

void HdhrPanel::clear_list() {
  channels_.clear();
  checks_.clear();
  for (auto* child : list_box_.get_children()) {
    list_box_.remove(*child);
  }
}

void HdhrPanel::populate_list() {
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
      check->signal_toggled().connect([this] { update_add_button(); });
    }

    auto* label = Gtk::manage(new Gtk::Label(
        already ? channel.display_name() + "  — already added" : channel.display_name(),
        Gtk::ALIGN_START));
    label->set_ellipsize(Pango::ELLIPSIZE_END);
    label->set_hexpand(true);

    box->pack_start(*check, Gtk::PACK_SHRINK);
    box->pack_start(*label, Gtk::PACK_EXPAND_WIDGET);
    row->add(*box);
    list_box_.append(*row);
    checks_.push_back(check);
  }
  list_box_.show_all();
}

void HdhrPanel::set_all_checks(bool active) {
  for (auto* check : checks_) {
    if (check->get_sensitive()) {
      check->set_active(active);
    }
  }
  update_add_button();
}

bool HdhrPanel::saved_consent() const {
  if (!device_base_) {
    return false;
  }
  const auto it = config_.guide_consent.find(*device_base_);
  return it != config_.guide_consent.end() && it->second;
}

void HdhrPanel::update_add_button() {
  const bool adding = !selected_channels().empty();
  // A tuner already added can still have its answer changed here.
  const bool consent_changed = device_base_ && share_device_id() != saved_consent();
  add_btn_.set_label(adding || !consent_changed ? "Add selected" : "Save");
  add_btn_.set_sensitive(!fetching_ && (adding || consent_changed));
}

std::vector<HdhrChannel> HdhrPanel::selected_channels() const {
  std::vector<HdhrChannel> selected;
  for (size_t i = 0; i < channels_.size() && i < checks_.size(); ++i) {
    if (!existing_urls_.count(channels_[i].url) && checks_[i]->get_active()) {
      selected.push_back(channels_[i]);
    }
  }
  return selected;
}

void HdhrPanel::on_add_clicked() {
  const auto selected = selected_channels();
  const bool share = share_device_id();
  if (!config_.on_add || !config_.on_add(selected, device_base_, share)) {
    return;  // the presenter reported the error
  }
  for (const auto& channel : selected) {
    existing_urls_.insert(channel.url);
  }
  if (device_base_) {
    config_.guide_consent[*device_base_] = share;
  }
  populate_list();
  update_header();
  refresh_servers();
  update_add_button();
  if (selected.empty()) {
    set_status(share ? "Saved. The TV guide will be downloaded for this tuner."
                     : "Saved. No TV guide will be downloaded for this tuner.");
  } else {
    set_status("Added " + std::to_string(selected.size()) + " channel(s).");
  }
}

void HdhrPanel::show_share_info() {
  TV_LOG_DEBUG(log::kUi, "HDHomeRun tab: showing why the device ID is shared");
  auto* window = dynamic_cast<Gtk::Window*>(get_toplevel());
  Gtk::MessageDialog info("Why share the device ID?", false, Gtk::MESSAGE_INFO,
                          Gtk::BUTTONS_CLOSE, true);
  if (window) {
    info.set_transient_for(*window);
  }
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
      "You can change this later: open Settings → Manage Connections…, fetch this "
      "tuner's lineup on the HDHomeRun tab and flip the switch.");
  info.run();
}

}  // namespace tv
