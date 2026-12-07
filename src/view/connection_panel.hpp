#pragma once

#include "infra/background.hpp"

#include <functional>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

/**
 * One tab of Settings → Manage Connections…: the layout every service shares,
 * so HDHomeRun, Jellyfin and Navidrome set up the same way.
 *
 *   header       what is connected now ("Signed in as …", "1 tuner in use: …")
 *   Server:      [servers in use and found on the network ▾] [Scan]
 *   Address:     [typed or picked address] [extra button]
 *   …            rows and widgets of the service (subclass)
 *   status       one line, ellipsised; errors in the theme's error colour
 *   buttons      right-aligned actions (subclass)
 *
 * The network is scanned the first time the tab is shown (activate()).
 * Background work never blocks: results arrive through bg::post and are
 * dropped once the panel is gone.
 */
class ConnectionPanel : public Gtk::Box {
 public:
  struct Server {
    std::string label;    // "Living Room · http://192.168.1.40:8096"
    std::string address;  // base URL
    std::string tooltip;  // longer description; empty: the label
  };

  ~ConnectionPanel() override;

  /** The tab was shown: scans the network the first time. */
  void activate();
  /** Lines the form's labels up with other tabs' (one group for all tabs). */
  void share_label_width(const Glib::RefPtr<Gtk::SizeGroup>& group);

 protected:
  /** `discover` runs on a worker thread and may throw. */
  ConnectionPanel(std::string service, const std::string& placeholder,
                  std::function<std::vector<Server>()> discover);

  /** Connections already set up, listed first and marked "in use". */
  virtual std::vector<Server> servers_in_use() const = 0;
  /** Busy panels keep their address while a scan finishes. */
  virtual bool busy() const { return false; }

  /** A labelled row in the form grid, with an optional widget at its end. */
  void add_row(const std::string& label, Gtk::Widget& widget, Gtk::Widget* extra = nullptr);
  /** Packs the status line and the button row; call once, after the service's widgets. */
  void finish_layout();
  void set_header(const std::string& text);
  void set_status(const std::string& text, bool error = false,
                  const std::string& details = "");
  /** Rebuilds the server list: servers in use first, then those found. */
  void refresh_servers();

  const std::string service_;
  bg::LifetimePtr life_ = bg::Lifetime::create();

  Gtk::Label header_;
  Gtk::Grid grid_;
  Gtk::Entry url_entry_;
  Gtk::Label status_label_;
  Gtk::ButtonBox buttons_{Gtk::ORIENTATION_HORIZONTAL};

 private:
  void start_discovery();
  void on_discovered(std::vector<Server> found, const std::string& error);
  void on_server_changed();

  std::function<std::vector<Server>()> discover_;
  std::vector<Gtk::Label*> labels_;
  std::vector<Server> found_;
  std::vector<Server> listed_;
  std::string scan_error_;
  bool activated_ = false;
  bool discovering_ = false;
  bool scanned_ = false;
  bool filling_ = false;
  int row_ = 0;

  Gtk::ComboBoxText server_combo_;
  Gtk::Button scan_btn_{"Scan"};
};

}  // namespace tv
