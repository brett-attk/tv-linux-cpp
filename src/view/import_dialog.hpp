#pragma once

#include "infra/background.hpp"
#include "model/hdhomerun.hpp"
#include "model/hdhr_discover.hpp"

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

class HdhrImportDialog : public Gtk::Dialog {
 public:
  explicit HdhrImportDialog(Gtk::Window& parent,
                            const std::vector<std::string>& existing_urls = {});
  ~HdhrImportDialog() override;

  std::vector<HdhrChannel> get_selected_channels() const;

 private:
  void on_destroyed();
  void on_fetch_clicked();
  void on_fetch_failed(const std::string& message);
  void on_fetch_ok(const std::vector<HdhrChannel>& channels);
  void clear_list();
  void populate_list();
  void set_all_checks(bool active);
  void update_ok_sensitivity();
  void start_discovery();
  void on_discovery_done(std::vector<HdhrDevice> devices,
                         const std::string& error);
  void on_device_changed();
  /** Sets the one-line status; `details` (or the text) becomes its tooltip. */
  void set_status(const std::string& text, const std::string& details = "");

  std::set<std::string> existing_urls_;
  std::vector<HdhrChannel> channels_;
  std::vector<Gtk::CheckButton*> checks_;
  bool fetching_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();
  std::vector<HdhrDevice> devices_;
  bool discovering_ = false;
  bool filling_combo_ = false;

  Gtk::ComboBoxText device_combo_;
  Gtk::Button scan_btn_{"Scan"};

  Gtk::Entry url_entry_;
  Gtk::Button fetch_btn_{"Fetch"};
  Gtk::Label status_label_;
  Gtk::Button select_all_btn_{"Select all"};
  Gtk::Button select_none_btn_{"Select none"};
  Gtk::ListBox list_box_;
};

}  // namespace tv
