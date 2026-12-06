#pragma once

#include "infra/background.hpp"
#include "model/media_provider.hpp"
#include "model/virtual_channel.hpp"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

/**
 * Settings → New Virtual Channel… / New Music Channel… (and Edit… on such a
 * channel): a short wizard that asks what should air (shows, movies, genres
 * or a collection; or playlists, artists, albums or genres for music), which
 * ones, the channel's name, order and breaks, then previews the first hours
 * of the schedule. Library lookups run in the background through `source`.
 *
 * run() returns RESPONSE_OK when the user chose Create/Save; definition()
 * and pool() then describe the channel (the pool is already resolved).
 */
class VirtualWizard : public Gtk::Dialog {
 public:
  VirtualWizard(Gtk::Window& parent, ProviderPtr source,
                const VirtualChannelDef* existing = nullptr);
  ~VirtualWizard() override;

  const VirtualChannelDef& definition() const { return result_; }
  const std::vector<PoolItem>& pool() const { return pool_; }

 private:
  enum Step { kKind = 0, kPick, kOptions, kPreview, kStepCount };
  static constexpr int kBack = 1;
  static constexpr int kNext = 2;

  using Choice = LibraryEntry;
  static constexpr int kKindCount = 4;

  class Columns : public Gtk::TreeModel::ColumnRecord {
   public:
    Columns() {
      add(selected);
      add(label);
      add(detail);
      add(id);
    }
    Gtk::TreeModelColumn<bool> selected;
    Gtk::TreeModelColumn<Glib::ustring> label;
    Gtk::TreeModelColumn<Glib::ustring> detail;
    Gtk::TreeModelColumn<Glib::ustring> id;
  };

  Gtk::Widget* build_kind_page();
  Gtk::Widget* build_pick_page();
  Gtk::Widget* build_options_page();
  Gtk::Widget* build_preview_page();

  void on_response_early(int response);
  void go(int step);
  void update_buttons();
  SourceKind kind() const;

  void load_choices();
  void on_choices(SourceKind kind, std::vector<Choice> choices, const std::string& error);
  void fill_choices();
  void on_toggled(const Glib::ustring& path);
  std::vector<VirtualSource> selected_sources() const;
  void update_selection_label();
  void suggest_name();

  VirtualChannelDef make_def() const;
  void build_preview();
  void on_preview(int request, std::optional<std::vector<PoolItem>> pool,
                  const std::string& error);

  ProviderPtr source_;
  bool music_ = false;
  std::vector<SourceKind> kinds_;  // one per kind radio
  bool editing_ = false;
  VirtualChannelDef base_;  // vid, seed, created
  VirtualChannelDef result_;
  std::vector<PoolItem> pool_;
  std::set<std::string> preselected_;
  int step_ = kKind;

  std::map<SourceKind, std::vector<Choice>> choices_;
  std::set<SourceKind> loading_;
  std::map<SourceKind, std::set<std::string>> selected_;  // by kind, survives refilling
  bool preview_loading_ = false;
  int preview_request_ = 0;
  std::string preview_key_;
  bool name_auto_ = true;
  bool setting_name_ = false;
  bg::LifetimePtr life_ = bg::Lifetime::create();

  // Layout
  std::vector<Gtk::Label*> step_labels_;
  Gtk::Stack stack_;
  Gtk::Button* back_btn_ = nullptr;
  Gtk::Button* next_btn_ = nullptr;

  // Kind page: one radio per entry of kinds_.
  Gtk::RadioButton kind_radios_[kKindCount];

  // Pick page
  Gtk::Label pick_title_;
  Gtk::SearchEntry search_;
  Columns columns_;
  Glib::RefPtr<Gtk::ListStore> store_;
  Glib::RefPtr<Gtk::TreeModelFilter> filter_;
  Gtk::TreeView tree_;
  Gtk::Label pick_status_;

  // Options page
  Gtk::Entry name_entry_;
  Gtk::RadioButton sequential_radio_;
  Gtk::RadioButton shuffle_radio_{"S_huffle: a random mix that stays the same once planned",
                                  true};
  Gtk::SpinButton break_spin_;        // break length, minutes
  Gtk::SpinButton break_every_spin_;  // music: minutes of songs between breaks

  // Preview page
  Gtk::Label preview_summary_;
  Gtk::ListBox preview_list_;
};

}  // namespace tv
