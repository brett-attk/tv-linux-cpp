#pragma once

#include "infra/background.hpp"
#include "model/media_provider.hpp"
#include "model/virtual_channel.hpp"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <gtkmm.h>

namespace tv {

class ChannelTypeIcon;

/**
 * Settings → Add Virtual Channel… (and Edit… on such a channel): a short
 * wizard that asks the type of channel (video from Jellyfin or music from
 * Navidrome, each with the mark the channel list uses), what should air
 * (shows, movies, genres or a collection; or playlists, artists, albums or
 * genres for music), which ones, the channel's name, order and breaks, then
 * previews the first hours of the schedule. A type can only be picked once
 * its connection is set up. Library lookups run in the background through
 * the chosen provider.
 *
 * run() returns RESPONSE_OK when the user chose Create/Save; definition()
 * and pool() then describe the channel (the pool is already resolved).
 */
class VirtualWizard : public Gtk::Dialog {
 public:
  /** The current provider of a type (may be null or signed out). */
  using ProviderFor = std::function<ProviderPtr(Provider)>;
  /** Opens Manage Connections on a type's tab, over `parent`; returns when it closes. */
  using OpenConnections = std::function<void(Provider, Gtk::Window& parent)>;

  /** Add: starts by asking the type of channel. */
  VirtualWizard(Gtk::Window& parent, ProviderFor provider_for, OpenConnections open_connections);
  /** Edit: the type is fixed by `existing`; starts at what to air. */
  VirtualWizard(Gtk::Window& parent, ProviderPtr source, const VirtualChannelDef& existing);
  ~VirtualWizard() override;

  const VirtualChannelDef& definition() const { return result_; }
  const std::vector<PoolItem>& pool() const { return pool_; }

 private:
  enum Step { kType = 0, kKind, kPick, kOptions, kPreview, kStepCount };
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

  /** One choice on the type page: radio (icon + name), hint, and a set-up message. */
  struct TypeOption {
    Provider provider = Provider::Jellyfin;
    Gtk::RadioButton radio;
    ChannelTypeIcon* icon = nullptr;
    Gtk::Box* setup_row = nullptr;  // shown while the type has no connection
  };

  void build_layout();
  Gtk::Widget* build_type_page();
  Gtk::Widget* build_kind_page();
  Gtk::Widget* build_pick_page();
  Gtk::Widget* build_options_page();
  Gtk::Widget* build_preview_page();

  /** Rechecks which types have a connection; picks one that does. */
  void refresh_types();
  bool type_available(Provider type) const;
  Provider chosen_type() const;
  /** Switches the later pages to `source` (resets choices when its type changes). */
  void apply_source(ProviderPtr source);
  /** Options-page texts for video or music. */
  void apply_texts(bool music);
  /** Fixes the page area at the size both types' texts need, so Next never resizes it. */
  void reserve_size();

  void on_response_early(int response);
  void go(int step);
  void update_buttons();
  SourceKind kind() const;

  void load_choices();
  void on_choices(int generation, SourceKind kind, std::vector<Choice> choices,
                  const std::string& error);
  void fill_choices();
  void on_toggled(const Glib::ustring& path);
  std::vector<VirtualSource> selected_sources() const;
  void update_selection_label();
  void suggest_name();

  VirtualChannelDef make_def() const;
  void build_preview();
  void on_preview(int request, std::optional<std::vector<PoolItem>> pool,
                  const std::string& error);

  ProviderFor provider_for_;
  OpenConnections open_connections_;
  ProviderPtr source_;
  bool music_ = false;
  int first_step_ = kType;
  int source_generation_ = 0;  // bumped when the provider changes
  bool types_checked_ = false;  // refresh_types() has logged each type once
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

  // Type page: Jellyfin, then Navidrome.
  TypeOption types_[2];  // [0] Jellyfin, [1] Navidrome (set in build_type_page)
  // Step list: the chosen type's mark next to "Type".
  ChannelTypeIcon* step_tv_icon_ = nullptr;
  ChannelTypeIcon* step_music_icon_ = nullptr;

  // Kind page: one radio per entry of kinds_.
  Gtk::Label kind_heading_;
  Gtk::Label kind_subtitle_;
  Gtk::RadioButton kind_radios_[kKindCount];
  Gtk::Label kind_hints_[kKindCount];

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
  Gtk::Label break_every_label_{"Station break every:", Gtk::ALIGN_START};
  Gtk::Label break_every_unit_{"minutes of music", Gtk::ALIGN_START};
  Gtk::Label break_label_{"", Gtk::ALIGN_START};
  Gtk::Label break_unit_{"", Gtk::ALIGN_START};
  Gtk::Label options_note_{"", Gtk::ALIGN_START};

  // Preview page
  Gtk::Label preview_summary_;
  Gtk::ListBox preview_list_;
};

}  // namespace tv
