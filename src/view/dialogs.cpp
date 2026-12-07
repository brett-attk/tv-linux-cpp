#include "view/dialogs.hpp"
#include "util/text.hpp"

#include "app.hpp"
#include "infra/app_icon.hpp"

#include <curl/curl.h>
#include <mpv/client.h>

#include <cctype>
#include <functional>
#include <regex>

namespace tv {
namespace {

bool valid_url(const std::string& url) {
  static const std::regex re(R"(^https?://[^/\s]+)", std::regex::icase);
  return std::regex_search(url, re);
}

void polish_about_dialog(Gtk::AboutDialog& dialog) {
  std::function<void(Gtk::Widget&)> walk = [&](Gtk::Widget& widget) {
    if (auto* label = dynamic_cast<Gtk::Label*>(&widget)) {
      label->set_selectable(false);
    }
    if (auto* container = dynamic_cast<Gtk::Container*>(&widget)) {
      for (auto* child : container->get_children()) {
        walk(*child);
      }
    }
  };
  walk(dialog);
}

}  // namespace

ChannelDialog::ChannelDialog(Gtk::Window& parent, const Glib::ustring& title,
                             const Channel* channel)
    : Gtk::Dialog(title, parent, true),
      error_label_("", Gtk::ALIGN_START) {
  add_button("_Cancel", Gtk::RESPONSE_CANCEL);
  add_button("_OK", Gtk::RESPONSE_OK);
  set_default_response(Gtk::RESPONSE_OK);
  set_resizable(false);

  auto* grid = Gtk::manage(new Gtk::Grid());
  grid->set_column_spacing(8);
  grid->set_row_spacing(8);
  grid->set_margin_top(12);
  grid->set_margin_bottom(12);
  grid->set_margin_start(12);
  grid->set_margin_end(12);
  get_content_area()->add(*grid);

  auto* name_label = Gtk::manage(new Gtk::Label("Channel name:", Gtk::ALIGN_START));
  name_entry_.set_placeholder_text("NBC");
  name_entry_.set_hexpand(true);
  name_entry_.set_activates_default(true);

  auto* url_label = Gtk::manage(new Gtk::Label("URL:", Gtk::ALIGN_START));
  url_entry_.set_placeholder_text("http://192.168.1.27:5004/auto/v2.1");
  url_entry_.set_width_chars(42);
  url_entry_.set_hexpand(true);
  url_entry_.set_activates_default(true);

  if (channel) {
    name_entry_.set_text(channel->name);
    url_entry_.set_text(channel->url);
  }

  grid->attach(*name_label, 0, 0, 1, 1);
  grid->attach(name_entry_, 1, 0, 1, 1);
  grid->attach(*url_label, 0, 1, 1, 1);
  grid->attach(url_entry_, 1, 1, 1, 1);

  error_label_.get_style_context()->add_class("error");
  error_label_.set_no_show_all(true);
  grid->attach(error_label_, 0, 2, 2, 1);
  show_all();
}

std::optional<std::pair<std::string, std::string>> ChannelDialog::get_values() {
  const std::string name = name_entry_.get_text();
  const std::string url = url_entry_.get_text();
  const std::string name_t = trim(name);
  const std::string url_t = trim(url);
  if (name_t.empty()) {
    error_label_.set_text("Enter a channel name.");
    error_label_.show();
    return std::nullopt;
  }
  if (!valid_url(url_t)) {
    error_label_.set_text("Enter an http:// or https:// URL.");
    error_label_.show();
    return std::nullopt;
  }
  return std::make_pair(name_t, url_t);
}

bool confirm_remove(Gtk::Window& parent, const std::string& channel_name) {
  Gtk::MessageDialog dialog(parent, "Remove channel \"" + channel_name + "\"?",
                            false, Gtk::MESSAGE_QUESTION, Gtk::BUTTONS_NONE,
                            true);
  dialog.add_button("_Cancel", Gtk::RESPONSE_CANCEL);
  dialog.add_button("Remove", Gtk::RESPONSE_OK);
  return dialog.run() == Gtk::RESPONSE_OK;
}

void show_about(Gtk::Window& parent) {
  static constexpr const char* kRepoUrl = "https://github.com/brett-attk/tv-linux-cpp";
  static constexpr const char* kIssuesUrl = "https://github.com/brett-attk/tv-linux-cpp/issues";

  Gtk::AboutDialog dialog;
  dialog.set_transient_for(parent);
  dialog.set_modal(true);
  dialog.set_program_name(kAppDisplayName);
#ifndef TV_CPP_VERSION
#define TV_CPP_VERSION "0.0.0-dev"
#endif
  dialog.set_version(TV_CPP_VERSION);
  dialog.set_comments(
      "Watch live TV from an HDHomeRun tuner, and schedule your own channels "
      "from Jellyfin and Navidrome.");
  dialog.set_website(kRepoUrl);
  dialog.set_website_label("Project on GitHub");
  dialog.set_copyright("Copyright © 2026");
  dialog.set_license_type(Gtk::LICENSE_MIT_X11);
  if (auto icon = load_app_icon(128)) {
    dialog.set_logo(icon);
  } else {
    dialog.set_logo_icon_name("tv-cpp");
  }

  // The versions it runs with: what a bug report needs, under Credits.
  const unsigned long mpv_api = mpv_client_api_version();
  const curl_version_info_data* curl = curl_version_info(CURLVERSION_NOW);
  dialog.add_credit_section(
      "Built with",
      {Glib::ustring::compose("GTK %1.%2.%3 https://www.gtk.org", gtk_get_major_version(),
                              gtk_get_minor_version(), gtk_get_micro_version()),
       Glib::ustring::compose("libmpv (client API %1.%2) https://mpv.io", mpv_api >> 16,
                              mpv_api & 0xffff),
       Glib::ustring::compose("libcurl %1 https://curl.se", curl ? curl->version : "?")});

  // A second link, for problems: right under the website link where GTK's
  // layout allows, else at the bottom of the dialog.
  auto* report = Gtk::manage(new Gtk::LinkButton(kIssuesUrl, "Report an issue"));
  report->set_halign(Gtk::ALIGN_CENTER);
  report->set_relief(Gtk::RELIEF_NONE);
  report->show();
  bool placed = false;
  std::function<void(Gtk::Widget&)> place = [&](Gtk::Widget& widget) {
    if (placed) {
      return;
    }
    auto* label = dynamic_cast<Gtk::Label*>(&widget);
    auto* box = label ? dynamic_cast<Gtk::Box*>(label->get_parent()) : nullptr;
    if (box && label->get_label().find(kRepoUrl) != Glib::ustring::npos) {
      box->pack_start(*report, Gtk::PACK_SHRINK);
      int position = 0;
      for (auto* child : box->get_children()) {
        if (child == label) {
          break;
        }
        ++position;
      }
      box->reorder_child(*report, position + 1);
      placed = true;
      return;
    }
    if (auto* container = dynamic_cast<Gtk::Container*>(&widget)) {
      for (auto* child : container->get_children()) {
        place(*child);
      }
    }
  };
  place(dialog);
  if (!placed) {
    dialog.get_content_area()->pack_start(*report, Gtk::PACK_SHRINK);
  }

  polish_about_dialog(dialog);
  dialog.run();
}

}  // namespace tv
