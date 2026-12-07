#pragma once

#include "view/import_dialog.hpp"
#include "view/server_dialog.hpp"

#include <gtkmm.h>

namespace tv {

/**
 * Settings → Manage Connections…: one window with a tab per source. Each
 * tab applies its changes at once (through its panel's callbacks), so the
 * window stays open while several connections are set up; Close ends it.
 * A tab scans the network the first time it is shown.
 */
class ConnectionsDialog : public Gtk::Dialog {
 public:
  enum class Tab { HdHomeRun = 0, Jellyfin = 1, Navidrome = 2 };

  ConnectionsDialog(Gtk::Window& parent, HdhrPanel::Config hdhr,
                    ServerLoginPanel::Config jellyfin, ServerLoginPanel::Config navidrome,
                    Tab open_on = Tab::HdHomeRun);

 private:
  ConnectionPanel* panel_at(int page);

  Gtk::Notebook notebook_;
  HdhrPanel hdhr_;
  ServerLoginPanel jellyfin_;
  ServerLoginPanel navidrome_;
};

}  // namespace tv
