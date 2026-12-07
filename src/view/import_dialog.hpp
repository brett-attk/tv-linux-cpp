#pragma once

#include "model/hdhomerun.hpp"
#include "view/connection_panel.hpp"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

/**
 * The HDHomeRun tab of Manage Connections: pick a tuner found on the LAN (or
 * type its address), fetch its lineup, add channels, and choose whether its
 * device ID may be shared for the online TV guide. Tuners whose channels are
 * already in the list are shown first, so their lineup and consent can be
 * revisited.
 */
class HdhrPanel : public ConnectionPanel {
 public:
  struct Config {
    /** Stream URLs of the channels already in the list. */
    std::vector<std::string> existing_urls;
    /** Saved answers per device base URL (see AppSettings::guide_consent). */
    std::map<std::string, bool> guide_consent;
    /**
     * UI thread: add `channels` (may be empty) and, when `device_base` is set,
     * save whether it may share its device ID. False if nothing was saved.
     */
    std::function<bool(const std::vector<HdhrChannel>& channels,
                       const std::optional<std::string>& device_base, bool share)>
        on_add;
    /** Tuner discovery (worker thread); empty: search the LAN. */
    std::function<std::vector<Server>()> discover;
    /** Reads a tuner's lineup (worker thread; throws); empty: fetch_lineup(). */
    std::function<std::vector<HdhrChannel>(const std::string& device_url)> fetch_lineup;
  };

  explicit HdhrPanel(Config config);

 protected:
  std::vector<Server> servers_in_use() const override;
  bool busy() const override { return fetching_; }

 private:
  std::set<std::string> devices_in_use() const;
  void update_header();
  void on_fetch_clicked();
  void on_fetch_failed(const std::string& message);
  void on_fetch_ok(std::vector<HdhrChannel> channels);
  void clear_list();
  void populate_list();
  void set_all_checks(bool active);
  void update_add_button();
  void on_add_clicked();
  std::vector<HdhrChannel> selected_channels() const;
  bool saved_consent() const;
  bool share_device_id() const { return share_switch_.get_active(); }
  /** Explains what the device ID is shared for, and what is lost without it. */
  void show_share_info();

  Config config_;
  std::set<std::string> existing_urls_;
  std::optional<std::string> device_base_;  // whose lineup is shown
  std::vector<HdhrChannel> channels_;
  std::vector<Gtk::CheckButton*> checks_;
  bool fetching_ = false;

  Gtk::Button fetch_btn_{"Fetch lineup"};
  Gtk::Button select_all_btn_{"Select all"};
  Gtk::Button select_none_btn_{"Select none"};
  Gtk::ListBox list_box_;
  Gtk::Switch share_switch_;
  Gtk::Button share_info_btn_;
  Gtk::Button add_btn_{"Add selected"};
};

}  // namespace tv
