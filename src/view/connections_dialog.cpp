#include "view/connections_dialog.hpp"

#include "infra/log.hpp"

namespace tv {

ConnectionsDialog::ConnectionsDialog(Gtk::Window& parent, HdhrPanel::Config hdhr,
                                     ServerLoginPanel::Config jellyfin,
                                     ServerLoginPanel::Config navidrome, Tab open_on)
    : Gtk::Dialog("Manage Connections", parent, true),
      hdhr_(std::move(hdhr)),
      jellyfin_(std::move(jellyfin)),
      navidrome_(std::move(navidrome)) {
  add_button("_Close", Gtk::RESPONSE_CLOSE);
  set_default_size(540, 600);

  // Fields start at the same place on every tab.
  auto labels = Gtk::SizeGroup::create(Gtk::SIZE_GROUP_HORIZONTAL);
  for (auto* panel : {static_cast<ConnectionPanel*>(&hdhr_), static_cast<ConnectionPanel*>(&jellyfin_),
                      static_cast<ConnectionPanel*>(&navidrome_)}) {
    panel->share_label_width(labels);
  }
  notebook_.append_page(hdhr_, "HDHomeRun");
  notebook_.append_page(jellyfin_, "Jellyfin");
  notebook_.append_page(navidrome_, "Navidrome");
  get_content_area()->pack_start(notebook_, Gtk::PACK_EXPAND_WIDGET);

  // Open on the requested tab before listening for switches: showing the
  // window switches to a page, and that must not scan a tab nobody looked at
  // (Navidrome's scan probes the subnet).
  show_all();
  const int page = static_cast<int>(open_on);
  notebook_.set_current_page(page);
  notebook_.signal_switch_page().connect([this](Gtk::Widget* child, guint switched) {
    TV_LOG_DEBUG(log::kUi, "Manage Connections: {} tab", notebook_.get_tab_label_text(*child).raw());
    if (auto* panel = panel_at(static_cast<int>(switched))) {
      panel->activate();
    }
  });
  if (auto* panel = panel_at(page)) {
    panel->activate();
  }
}

ConnectionPanel* ConnectionsDialog::panel_at(int page) {
  switch (page) {
    case static_cast<int>(Tab::HdHomeRun):
      return &hdhr_;
    case static_cast<int>(Tab::Jellyfin):
      return &jellyfin_;
    case static_cast<int>(Tab::Navidrome):
      return &navidrome_;
    default:
      return nullptr;
  }
}

}  // namespace tv
