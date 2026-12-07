#include "view/virtual_wizard.hpp"

#include "infra/log.hpp"
#include "view/channel_type_icon.hpp"

#include <chrono>
#include <algorithm>
#include <cctype>
#include <ctime>

namespace tv {
namespace {

constexpr const char* kStepNames[] = {"Type", "What to air", "Choose", "Options", "Preview"};

std::string lower(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

std::string kind_noun(SourceKind kind, bool music) {
  switch (kind) {
    case SourceKind::Genre:
      return music ? "genres" : "movie genres";
    case SourceKind::Series:
      return "shows";
    case SourceKind::Movie:
      return "movies";
    case SourceKind::Collection:
      return "collections";
    case SourceKind::Artist:
      return "artists";
    case SourceKind::Album:
      return "albums";
    case SourceKind::Playlist:
      return "playlists";
  }
  return "items";
}

struct KindText {
  const char* label;  // with a mnemonic
  const char* hint;
};

KindText kind_text(SourceKind kind, bool music) {
  switch (kind) {
    case SourceKind::Series:
      return {"Pick _TV shows", "A lineup of TV series you choose."};
    case SourceKind::Movie:
      return {"Pick _movies", "A movie channel from titles you choose."};
    case SourceKind::Genre:
      return music ? KindText{"_Genres", "Every song in one or more genres, e.g. Jazz."}
                   : KindText{"Movies by _genre", "Every movie in one or more genres, e.g. Comedy."};
    case SourceKind::Collection:
      return {"A _collection or playlist", "Everything in a Jellyfin collection or playlist."};
    case SourceKind::Playlist:
      return {"_Playlists", "Songs from one or more of your playlists, in playlist order."};
    case SourceKind::Artist:
      return {"_Artists", "Every song by the artists you choose, album by album."};
    case SourceKind::Album:
      return {"A_lbums", "The albums you choose, track by track."};
  }
  return {"", ""};
}

void set_heading(Gtk::Label& heading, const std::string& title) {
  heading.set_markup("<span size='large' weight='bold'>" + Glib::Markup::escape_text(title) +
                     "</span>");
}

Gtk::Box* page_box(const std::string& title, const std::string& subtitle) {
  auto* box = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 8));
  box->set_margin_start(18);
  box->set_margin_end(12);
  auto* heading = Gtk::manage(new Gtk::Label("", Gtk::ALIGN_START));
  heading->set_markup("<span size='large' weight='bold'>" +
                      Glib::Markup::escape_text(title) + "</span>");
  box->pack_start(*heading, Gtk::PACK_SHRINK);
  if (!subtitle.empty()) {
    auto* sub = Gtk::manage(new Gtk::Label(subtitle, Gtk::ALIGN_START));
    sub->set_line_wrap(true);
    sub->set_xalign(0.0f);
    sub->get_style_context()->add_class("dim-label");
    box->pack_start(*sub, Gtk::PACK_SHRINK);
  }
  return box;
}

}  // namespace

VirtualWizard::VirtualWizard(Gtk::Window& parent, ProviderFor provider_for,
                             OpenConnections open_connections)
    : Gtk::Dialog("Add Virtual Channel", parent, true),
      provider_for_(std::move(provider_for)),
      open_connections_(std::move(open_connections)),
      pick_title_("", Gtk::ALIGN_START),
      pick_status_("", Gtk::ALIGN_START),
      preview_summary_("", Gtk::ALIGN_START) {
  base_.vid = new_virtual_id();
  base_.seed = new_virtual_seed();
  first_step_ = kType;
  build_layout();
  refresh_types();
  go(kType);
}

VirtualWizard::VirtualWizard(Gtk::Window& parent, ProviderPtr source,
                             const VirtualChannelDef& existing)
    : Gtk::Dialog(std::string("Edit ") + (existing.music() ? "Music" : "Virtual") + " Channel",
                  parent, true),
      editing_(true),
      pick_title_("", Gtk::ALIGN_START),
      pick_status_("", Gtk::ALIGN_START),
      preview_summary_("", Gtk::ALIGN_START) {
  first_step_ = kKind;
  build_layout();
  // The type is fixed: show it on the (skipped) type page and in the step list.
  types_[existing.music() ? 1 : 0].radio.set_active(true);
  apply_source(std::move(source));
  base_ = existing;
  for (const auto& s : existing.sources) {
    selected_[s.kind].insert(s.id);
  }
  if (!existing.sources.empty()) {
    const auto it = std::find(kinds_.begin(), kinds_.end(), existing.sources.front().kind);
    if (it != kinds_.end()) {
      kind_radios_[it - kinds_.begin()].set_active(true);
    }
  }
  setting_name_ = true;
  name_entry_.set_text(existing.name);
  setting_name_ = false;
  name_auto_ = false;
  (existing.order == PlayOrder::Shuffle ? shuffle_radio_ : sequential_radio_).set_active(true);
  break_spin_.set_value(static_cast<double>(existing.filler_seconds) / 60.0);
  if (existing.break_every_seconds > 0) {
    break_every_spin_.set_value(static_cast<double>(existing.break_every_seconds) / 60.0);
  }
  go(kKind);
}

void VirtualWizard::build_layout() {
  add_button("_Cancel", Gtk::RESPONSE_CANCEL);
  back_btn_ = add_button("_Back", kBack);
  next_btn_ = add_button("_Next", kNext);
  set_default_response(kNext);
  set_default_size(720, 520);
  signal_response().connect(sigc::mem_fun(*this, &VirtualWizard::on_response_early), false);
  signal_hide().connect([this] { life_->end(); });

  auto* content = get_content_area();
  content->set_margin_top(12);
  content->set_margin_bottom(6);
  content->set_margin_start(12);
  content->set_margin_end(12);
  auto* body = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 0));
  content->pack_start(*body, Gtk::PACK_EXPAND_WIDGET);

  // Step list on the left; the chosen type's mark follows "Type".
  auto* steps = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 10));
  steps->set_margin_end(12);
  steps->set_size_request(130, -1);
  for (int i = 0; i < kStepCount; ++i) {
    auto* row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
    auto* label = Gtk::manage(new Gtk::Label("", Gtk::ALIGN_START));
    step_labels_.push_back(label);
    row->pack_start(*label, Gtk::PACK_SHRINK);
    if (i == kType) {
      step_tv_icon_ = Gtk::manage(new ChannelTypeIcon(false));
      step_music_icon_ = Gtk::manage(new ChannelTypeIcon(true));
      for (auto* icon : {step_tv_icon_, step_music_icon_}) {
        icon->set_no_show_all(true);
        row->pack_start(*icon, Gtk::PACK_SHRINK);
      }
    }
    steps->pack_start(*row, Gtk::PACK_SHRINK);
  }
  body->pack_start(*steps, Gtk::PACK_SHRINK);
  body->pack_start(*Gtk::manage(new Gtk::Separator(Gtk::ORIENTATION_VERTICAL)), Gtk::PACK_SHRINK);

  stack_.set_transition_type(Gtk::STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  stack_.set_hexpand(true);
  stack_.add(*build_type_page(), "type");
  stack_.add(*build_kind_page(), "kind");
  stack_.add(*build_pick_page(), "pick");
  stack_.add(*build_options_page(), "options");
  stack_.add(*build_preview_page(), "preview");
  body->pack_start(stack_, Gtk::PACK_EXPAND_WIDGET);
  show_all();
  reserve_size();
}

VirtualWizard::~VirtualWizard() { life_->end(); }

// ---- pages -----------------------------------------------------------------------

Gtk::Widget* VirtualWizard::build_type_page() {
  auto* box = page_box("What kind of channel?",
                       "Both play on a schedule, like broadcast TV or radio.");
  types_[0].provider = Provider::Jellyfin;
  types_[1].provider = Provider::Navidrome;
  struct Text {
    const char* name;
    const char* hint;
    const char* service;
  };
  const Text texts[] = {
      {"_Video channel", "Shows and movies from your Jellyfin server, like broadcast TV.",
       "Jellyfin"},
      {"_Music channel", "Songs from your Navidrome server, like a radio station.", "Navidrome"},
  };
  for (int i = 0; i < 2; ++i) {
    auto& option = types_[i];
    const auto& text = texts[i];
    // Radio child: the channel list's mark, larger, then the name.
    auto* face = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 8));
    face->set_margin_start(8);  // room between the radio's circle and the mark
    option.icon = Gtk::manage(new ChannelTypeIcon(option.provider == Provider::Navidrome, 1.6));
    auto* name = Gtk::manage(new Gtk::Label("", Gtk::ALIGN_START));
    name->set_markup_with_mnemonic("<b>" + std::string(text.name) + "</b>");
    name->set_mnemonic_widget(option.radio);
    face->pack_start(*option.icon, Gtk::PACK_SHRINK);
    face->pack_start(*name, Gtk::PACK_SHRINK);
    option.radio.add(*face);
    if (i > 0) {
      option.radio.join_group(types_[0].radio);
    }
    option.radio.signal_toggled().connect([this] { update_buttons(); });
    if (i > 0) {
      auto* gap = Gtk::manage(new Gtk::Box());
      gap->set_size_request(-1, 6);
      box->pack_start(*gap, Gtk::PACK_SHRINK);
    }
    box->pack_start(option.radio, Gtk::PACK_SHRINK);

    auto* hint = Gtk::manage(new Gtk::Label(text.hint, Gtk::ALIGN_START));
    hint->set_line_wrap(true);
    hint->set_xalign(0.0f);
    hint->set_margin_start(34);
    hint->get_style_context()->add_class("dim-label");
    box->pack_start(*hint, Gtk::PACK_SHRINK);

    // Shown while this type has no connection: why it can't be picked, and a way to fix it.
    option.setup_row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 6));
    option.setup_row->set_margin_start(34);
    auto* warn = Gtk::manage(new Gtk::Image());
    warn->set_from_icon_name("dialog-warning-symbolic", Gtk::ICON_SIZE_MENU);
    auto* message = Gtk::manage(new Gtk::Label(
        std::string("Set up a ") + text.service + " connection first.", Gtk::ALIGN_START));
    auto* setup = Gtk::manage(new Gtk::Button("Manage Connections\xe2\x80\xa6"));
    setup->set_relief(Gtk::RELIEF_NONE);
    setup->set_tooltip_text(std::string("Sign in to your ") + text.service + " server");
    const Provider type = option.provider;
    setup->signal_clicked().connect([this, type] {
      TV_LOG_DEBUG(log::kUi, "Add Virtual Channel: opening Manage Connections to set up {}",
                   type == Provider::Navidrome ? "Navidrome" : "Jellyfin");
      if (open_connections_) {
        open_connections_(type, *this);
      }
      refresh_types();
      update_buttons();
    });
    option.setup_row->pack_start(*warn, Gtk::PACK_SHRINK);
    option.setup_row->pack_start(*message, Gtk::PACK_SHRINK);
    option.setup_row->pack_start(*setup, Gtk::PACK_SHRINK);
    option.setup_row->set_no_show_all(true);
    for (auto* w : std::initializer_list<Gtk::Widget*>{warn, message, setup}) {
      w->show();
    }
    box->pack_start(*option.setup_row, Gtk::PACK_SHRINK);
  }
  return box;
}

Gtk::Widget* VirtualWizard::build_kind_page() {
  auto* box = page_box("", "");
  // page_box's heading is replaced by members, which name the source.
  box->remove(*box->get_children().front());
  kind_heading_.set_xalign(0.0f);
  box->pack_start(kind_heading_, Gtk::PACK_SHRINK);
  kind_subtitle_.set_line_wrap(true);
  kind_subtitle_.set_xalign(0.0f);
  kind_subtitle_.get_style_context()->add_class("dim-label");
  box->pack_start(kind_subtitle_, Gtk::PACK_SHRINK);
  for (int i = 0; i < kKindCount; ++i) {
    auto& radio = kind_radios_[i];
    radio.set_use_underline(true);
    if (i > 0) {
      radio.join_group(kind_radios_[0]);
    }
    radio.set_no_show_all(true);
    box->pack_start(radio, Gtk::PACK_SHRINK);
    auto& hint = kind_hints_[i];
    hint.set_xalign(0.0f);
    hint.set_line_wrap(true);
    hint.set_margin_start(26);
    hint.get_style_context()->add_class("dim-label");
    hint.set_no_show_all(true);
    box->pack_start(hint, Gtk::PACK_SHRINK);
  }
  return box;
}

Gtk::Widget* VirtualWizard::build_pick_page() {
  auto* box = page_box("", "");
  // page_box's heading is replaced by pick_title_, which names the kind.
  box->remove(*box->get_children().front());
  pick_title_.set_xalign(0.0f);
  box->pack_start(pick_title_, Gtk::PACK_SHRINK);
  box->reorder_child(pick_title_, 0);

  search_.set_placeholder_text("Search");
  search_.signal_search_changed().connect([this] { filter_->refilter(); });
  box->pack_start(search_, Gtk::PACK_SHRINK);

  store_ = Gtk::ListStore::create(columns_);
  filter_ = Gtk::TreeModelFilter::create(store_);
  filter_->set_visible_func([this](const Gtk::TreeModel::const_iterator& it) {
    const std::string needle = lower(search_.get_text());
    if (needle.empty()) {
      return true;
    }
    const Glib::ustring label = (*it)[columns_.label];
    return lower(label).find(needle) != std::string::npos;
  });
  tree_.set_model(filter_);
  tree_.set_headers_visible(false);
  tree_.set_enable_search(false);

  auto* toggle = Gtk::manage(new Gtk::CellRendererToggle());
  toggle->signal_toggled().connect(sigc::mem_fun(*this, &VirtualWizard::on_toggled));
  auto* toggle_col = Gtk::manage(new Gtk::TreeViewColumn());
  toggle_col->pack_start(*toggle, false);
  toggle_col->add_attribute(toggle->property_active(), columns_.selected);
  tree_.append_column(*toggle_col);

  auto* name_cell = Gtk::manage(new Gtk::CellRendererText());
  name_cell->property_ellipsize() = Pango::ELLIPSIZE_END;
  auto* name_col = Gtk::manage(new Gtk::TreeViewColumn("Name", *name_cell));
  name_col->add_attribute(name_cell->property_text(), columns_.label);
  name_col->set_expand(true);
  tree_.append_column(*name_col);

  auto* detail_cell = Gtk::manage(new Gtk::CellRendererText());
  detail_cell->property_foreground_rgba() = Gdk::RGBA("rgba(128,128,128,1)");
  auto* detail_col = Gtk::manage(new Gtk::TreeViewColumn("Details", *detail_cell));
  detail_col->add_attribute(detail_cell->property_text(), columns_.detail);
  tree_.append_column(*detail_col);

  // Clicking anywhere on a row toggles it.
  tree_.signal_row_activated().connect(
      [this](const Gtk::TreeModel::Path& path, Gtk::TreeViewColumn*) {
        on_toggled(path.to_string());
      });

  auto* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
  scrolled->set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
  scrolled->set_shadow_type(Gtk::SHADOW_IN);
  scrolled->set_vexpand(true);
  scrolled->add(tree_);
  box->pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);

  pick_status_.set_ellipsize(Pango::ELLIPSIZE_END);
  box->pack_start(pick_status_, Gtk::PACK_SHRINK);
  return box;
}

Gtk::Widget* VirtualWizard::build_options_page() {
  auto* box = page_box("Channel options", "");
  auto* grid = Gtk::manage(new Gtk::Grid());
  grid->set_row_spacing(10);
  grid->set_column_spacing(10);

  grid->attach(*Gtk::manage(new Gtk::Label("Name:", Gtk::ALIGN_START)), 0, 0, 1, 1);
  name_entry_.set_hexpand(true);
  name_entry_.set_activates_default(true);
  name_entry_.signal_changed().connect([this] {
    if (!setting_name_) {
      name_auto_ = false;
    }
    update_buttons();
  });
  grid->attach(name_entry_, 1, 0, 2, 1);

  auto* order_label = Gtk::manage(new Gtk::Label("Order:", Gtk::ALIGN_START));
  order_label->set_valign(Gtk::ALIGN_START);
  grid->attach(*order_label, 0, 1, 1, 1);
  sequential_radio_.set_use_underline(true);  // label set by apply_source()
  shuffle_radio_.join_group(sequential_radio_);
  sequential_radio_.set_active(true);
  auto* orders = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_VERTICAL, 4));
  orders->pack_start(sequential_radio_, Gtk::PACK_SHRINK);
  orders->pack_start(shuffle_radio_, Gtk::PACK_SHRINK);
  grid->attach(*orders, 1, 1, 2, 1);

  auto spin = [](Gtk::SpinButton& s, double lo, double hi, double value) {
    s.set_range(lo, hi);
    s.set_increments(1, 5);
    s.set_digits(0);
    s.set_value(value);
    s.set_halign(Gtk::ALIGN_START);
  };
  // Music only (shown by apply_source()): minutes of songs between breaks.
  spin(break_every_spin_, 5, 180, 30);
  for (auto* w : std::initializer_list<Gtk::Widget*>{&break_every_label_, &break_every_spin_,
                                                     &break_every_unit_}) {
    w->set_no_show_all(true);
  }
  // Texts that change with the type wrap instead of widening the window:
  // every page counts toward its size, even while another is shown.
  for (auto* label : {&break_every_unit_, &break_unit_}) {
    label->set_line_wrap(true);
    label->set_xalign(0.0f);
    label->set_max_width_chars(36);
    label->set_hexpand(true);
  }
  grid->attach(break_every_label_, 0, 2, 1, 1);
  grid->attach(break_every_spin_, 1, 2, 1, 1);
  grid->attach(break_every_unit_, 2, 2, 1, 1);
  grid->attach(break_label_, 0, 3, 1, 1);
  spin(break_spin_, 0, 30, 5);
  grid->attach(break_spin_, 1, 3, 1, 1);
  grid->attach(break_unit_, 2, 3, 1, 1);
  box->pack_start(*grid, Gtk::PACK_SHRINK);

  options_note_.set_line_wrap(true);
  options_note_.set_xalign(0.0f);
  options_note_.set_margin_top(12);
  options_note_.get_style_context()->add_class("dim-label");
  box->pack_start(options_note_, Gtk::PACK_SHRINK);
  return box;
}

Gtk::Widget* VirtualWizard::build_preview_page() {
  auto* box = page_box("Preview", "");
  preview_summary_.set_line_wrap(true);
  preview_summary_.set_xalign(0.0f);
  box->pack_start(preview_summary_, Gtk::PACK_SHRINK);
  preview_list_.set_selection_mode(Gtk::SELECTION_NONE);
  auto* scrolled = Gtk::manage(new Gtk::ScrolledWindow());
  scrolled->set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
  scrolled->set_shadow_type(Gtk::SHADOW_IN);
  scrolled->set_vexpand(true);
  scrolled->add(preview_list_);
  box->pack_start(*scrolled, Gtk::PACK_EXPAND_WIDGET);
  return box;
}

// ---- navigation ----------------------------------------------------------------------

bool VirtualWizard::type_available(Provider type) const {
  if (!provider_for_) {
    return false;
  }
  const auto provider = provider_for_(type);
  return provider && provider->signed_in();
}

Provider VirtualWizard::chosen_type() const {
  return types_[1].radio.get_active() ? Provider::Navidrome : Provider::Jellyfin;
}

void VirtualWizard::refresh_types() {
  bool chosen_ok = false;
  int first_ok = -1;
  for (int i = 0; i < 2; ++i) {
    auto& option = types_[i];
    const bool ok = type_available(option.provider);
    if (option.radio.get_sensitive() != ok || !types_checked_) {
      TV_LOG_DEBUG(log::kUi, "Add Virtual Channel: {} channels {}",
                   option.provider == Provider::Navidrome ? "music (Navidrome)"
                                                          : "video (Jellyfin)",
                   ok ? "available" : "unavailable: no connection set up");
    }
    option.radio.set_sensitive(ok);
    option.setup_row->set_visible(!ok);
    if (ok && first_ok < 0) {
      first_ok = i;
    }
    if (ok && option.radio.get_active()) {
      chosen_ok = true;
    }
  }
  if (!chosen_ok && first_ok >= 0) {
    types_[first_ok].radio.set_active(true);
  }
  types_checked_ = true;
}

void VirtualWizard::apply_source(ProviderPtr source) {
  const bool changed = !source_ || !source || source_->kind() != source->kind();
  source_ = std::move(source);
  music_ = source_ && source_->kind() == Provider::Navidrome;
  kinds_ = source_ ? source_->source_kinds() : std::vector<SourceKind>{};
  kinds_.resize(std::min<std::size_t>(kinds_.size(), kKindCount));
  if (changed) {
    // Nothing chosen for the other library carries over.
    ++source_generation_;
    choices_.clear();
    selected_.clear();
    loading_.clear();
    pool_.clear();
    preview_key_.clear();
    ++preview_request_;
    preview_loading_ = false;
    name_auto_ = true;
    setting_name_ = true;
    name_entry_.set_text("");
    setting_name_ = false;
    const auto vid = base_.vid;
    const auto seed = base_.seed;
    base_ = default_def(music_ ? Provider::Navidrome : Provider::Jellyfin);
    base_.vid = vid;
    base_.seed = seed;
    sequential_radio_.set_active(true);
    break_spin_.set_value(static_cast<double>(base_.filler_seconds) / 60.0);
    if (base_.break_every_seconds > 0) {
      break_every_spin_.set_value(static_cast<double>(base_.break_every_seconds) / 60.0);
    }
    if (!kinds_.empty()) {
      kind_radios_[0].set_active(true);
    }
  }

  // What to air.
  for (int i = 0; i < kKindCount; ++i) {
    const bool used = static_cast<std::size_t>(i) < kinds_.size();
    if (used) {
      const auto text = kind_text(kinds_[static_cast<std::size_t>(i)], music_);
      kind_radios_[i].set_label(text.label);
      kind_radios_[i].set_use_underline(true);
      kind_hints_[i].set_text(text.hint);
    }
    kind_radios_[i].set_visible(used);
    kind_hints_[i].set_visible(used);
  }

  apply_texts(music_);

  // The step list keeps the chosen type's mark in view.
  step_tv_icon_->set_visible(source_ && !music_);
  step_music_icon_->set_visible(source_ && music_);
}

void VirtualWizard::apply_texts(bool music) {
  set_heading(kind_heading_, music ? "What should this channel play?"
                                   : "What should this channel air?");
  kind_subtitle_.set_text(std::string("Pick where its ") + (music ? "music" : "programs") +
                          " comes from. You can change this later with Edit\xe2\x80\xa6 on "
                          "the channel.");
  // Options.
  sequential_radio_.set_label(music ? "_Sequential: songs in the order listed"
                                     : "_Sequential: episodes in order, shows taking turns");
  break_every_label_.set_visible(music);
  break_every_spin_.set_visible(music);
  break_every_unit_.set_visible(music);
  break_label_.set_text(music ? "Station break lasts:" : "Break between items:");
  break_unit_.set_text(music ? "minutes (the channel's name and what plays next, 0 for none)"
                              : "minutes (a \xe2\x80\x9c" "Coming up next\xe2\x80\x9d card)");
  options_note_.set_text(
      music ? "Like a radio station, a music channel plays on a schedule: tuning in joins "
               "whatever song is on, and it can't be paused or skipped."
             : "Like broadcast TV, a virtual channel plays on a schedule: tuning in joins "
               "whatever is on, and it can't be paused or skipped.");
}

void VirtualWizard::reserve_size() {
  // Every page counts toward the window's size, even while another is
  // shown, so texts that change with the type could widen the window when
  // Next is pressed. Measure with both types' texts and keep the larger.
  int width = 0;
  int height = 0;
  for (const bool music : {true, false}) {
    apply_texts(music);
    int min_w = 0, nat_w = 0, min_h = 0, nat_h = 0;
    stack_.get_preferred_width(min_w, nat_w);
    stack_.get_preferred_height_for_width(min_w, min_h, nat_h);
    width = std::max(width, min_w);
    height = std::max(height, min_h);
  }
  stack_.set_size_request(width, height);
}

void VirtualWizard::on_response_early(int response) {
  if (response != kBack && response != kNext) {
    return;
  }
  g_signal_stop_emission_by_name(gobj(), "response");  // keep the wizard open
  if (response == kBack) {
    go(std::max(step_ - 1, first_step_));
    return;
  }
  if (step_ == kType) {
    const auto type = chosen_type();
    if (!type_available(type)) {
      refresh_types();  // signed out meanwhile
      update_buttons();
      return;
    }
    TV_LOG_DEBUG(log::kUi, "Add Virtual Channel: chose a {} channel",
                 type == Provider::Navidrome ? "music (Navidrome)" : "video (Jellyfin)");
    apply_source(provider_for_(type));
    go(kKind);
    return;
  }
  if (step_ < kPreview) {
    go(step_ + 1);
    return;
  }
  if (pool_.empty() || preview_loading_) {
    return;
  }
  result_ = make_def();
  Gtk::Dialog::response(Gtk::RESPONSE_OK);
}

void VirtualWizard::go(int step) {
  step_ = std::clamp(step, first_step_, kStepCount - 1);
  const auto pages = stack_.get_children();  // one per step, built in the constructor
  if (static_cast<size_t>(step_) < pages.size()) {
    stack_.set_visible_child(*pages[static_cast<size_t>(step_)]);
  }
  for (int i = 0; i < kStepCount; ++i) {
    const std::string name = Glib::Markup::escape_text(kStepNames[i]);
    step_labels_[static_cast<size_t>(i)]->set_markup(
        i == step_ ? "<b>" + std::to_string(i + 1) + ". " + name + "</b>"
                   : "<span alpha='60%'>" + std::to_string(i + 1) + ". " + name + "</span>");
  }
  if (step_ == kType) {
    refresh_types();
  } else if (step_ == kPick) {
    load_choices();
    search_.grab_focus();
  } else if (step_ == kOptions) {
    suggest_name();
    name_entry_.grab_focus();
  } else if (step_ == kPreview) {
    build_preview();
  }
  update_buttons();
}

void VirtualWizard::update_buttons() {
  back_btn_->set_sensitive(step_ > first_step_);
  next_btn_->set_label(step_ == kPreview ? (editing_ ? "_Save" : "_Create") : "_Next");
  next_btn_->set_use_underline(true);
  bool ok = true;
  if (step_ == kType) {
    ok = type_available(chosen_type());
  } else if (step_ == kPick) {
    ok = !selected_sources().empty();
  } else if (step_ == kOptions) {
    ok = !Glib::ustring(name_entry_.get_text()).empty();
  } else if (step_ == kPreview) {
    ok = !preview_loading_ && !pool_.empty();
  }
  next_btn_->set_sensitive(ok);
}

SourceKind VirtualWizard::kind() const {
  for (std::size_t i = 0; i < kinds_.size(); ++i) {
    if (kind_radios_[i].get_active()) {
      return kinds_[i];
    }
  }
  return kinds_.empty() ? SourceKind::Series : kinds_.front();
}

// ---- choices ----------------------------------------------------------------------------

void VirtualWizard::load_choices() {
  const auto k = kind();
  const auto noun = kind_noun(k, music_);
  pick_title_.set_markup("<span size='large' weight='bold'>Choose " + noun + "</span>");
  fill_choices();
  if (choices_.count(k) || loading_.count(k) || !source_) {
    return;
  }
  loading_.insert(k);
  pick_status_.set_text("Loading " + noun + " from " + source_->service_name() +
                        "\xe2\x80\xa6");
  bg::run("wizard-browse", [life = life_, source = source_, generation = source_generation_, k,
                            noun, this] {
    std::vector<Choice> out;
    std::string error;
    const auto started = std::chrono::steady_clock::now();
    try {
      out = source->browse(k);
    } catch (const std::exception& exc) {
      error = exc.what();
      TV_LOG_WARN(log::kUi, "Could not list {} from {}: {}", noun, source->service_name(),
                  error);
    }
    if (error.empty()) {
      TV_LOG_DEBUG(log::kUi, "Listed {} {} from {} in {} ms", out.size(), noun,
                   source->service_name(),
                   static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - started)
                                              .count()));
    }
    bg::post(life, [this, generation, k, out = std::move(out), error]() mutable {
      on_choices(generation, k, std::move(out), error);
    });
  });
}

void VirtualWizard::on_choices(int generation, SourceKind k, std::vector<Choice> choices,
                               const std::string& error) {
  if (generation != source_generation_) {
    return;  // listed for the other library (both have genres)
  }
  loading_.erase(k);
  if (!error.empty()) {
    if (kind() == k) {
      pick_status_.set_text(error);
      pick_status_.set_tooltip_text(error);
    }
    return;  // not cached: going back and forth retries
  }
  choices_[k] = std::move(choices);
  if (kind() == k) {
    fill_choices();
  }
}

void VirtualWizard::fill_choices() {
  const auto k = kind();
  store_->clear();
  const auto it = choices_.find(k);
  if (it != choices_.end()) {
    const auto& chosen = selected_[k];
    for (const auto& c : it->second) {
      auto row = *store_->append();
      row[columns_.selected] = chosen.count(c.id) > 0;
      row[columns_.label] = c.label;
      row[columns_.detail] = c.detail;
      row[columns_.id] = c.id;
    }
  }
  update_selection_label();
  update_buttons();
}

void VirtualWizard::on_toggled(const Glib::ustring& path) {
  auto it = filter_->get_iter(Gtk::TreeModel::Path(path));
  if (!it) {
    return;
  }
  auto child = filter_->convert_iter_to_child_iter(it);
  const bool on = !(*child)[columns_.selected];
  (*child)[columns_.selected] = on;
  const std::string id = Glib::ustring((*child)[columns_.id]);
  if (on) {
    selected_[kind()].insert(id);
  } else {
    selected_[kind()].erase(id);
  }
  update_selection_label();
  update_buttons();
}

std::vector<VirtualSource> VirtualWizard::selected_sources() const {
  std::vector<VirtualSource> out;
  const auto k = kind();
  const auto sel = selected_.find(k);
  if (sel == selected_.end() || sel->second.empty()) {
    return out;
  }
  const auto list = choices_.find(k);
  if (list != choices_.end()) {
    for (const auto& c : list->second) {  // library order
      if (sel->second.count(c.id)) {
        out.push_back({k, c.id, c.label});
      }
    }
    return out;
  }
  // Not loaded yet (editing): keep the saved labels.
  for (const auto& s : base_.sources) {
    if (s.kind == k && sel->second.count(s.id)) {
      out.push_back(s);
    }
  }
  return out;
}

void VirtualWizard::update_selection_label() {
  const auto k = kind();
  if (loading_.count(k)) {
    return;
  }
  const auto total = choices_.count(k) ? choices_.at(k).size() : 0;
  const auto chosen = selected_sources().size();
  std::string text = std::to_string(chosen) + " of " + std::to_string(total) + " " +
                     kind_noun(k, music_) + " selected";
  if (chosen == 0) {
    text += " \xe2\x80\x94 tick one or more";
  }
  pick_status_.set_text(text);
  pick_status_.set_tooltip_text("");
}

void VirtualWizard::suggest_name() {
  if (!name_auto_) {
    return;
  }
  const auto sources = selected_sources();
  if (sources.empty()) {
    return;
  }
  std::string name = sources.front().label;
  if (kind() == SourceKind::Movie) {
    name = sources.size() == 1 ? sources.front().label : "Movie Night";
  } else if (sources.size() == 2) {
    name += " & " + sources[1].label;
  } else if (sources.size() > 2) {
    name += " & More";
  }
  if (kind() == SourceKind::Genre) {
    name += music_ ? " Radio" : " Movies";
  } else if (kind() == SourceKind::Artist) {
    name += " Radio";
  }
  setting_name_ = true;
  name_entry_.set_text(name);
  setting_name_ = false;
}

// ---- preview ------------------------------------------------------------------------------

VirtualChannelDef VirtualWizard::make_def() const {
  VirtualChannelDef def = base_;
  def.name = name_entry_.get_text();
  def.sources = selected_sources();
  def.order = shuffle_radio_.get_active() ? PlayOrder::Shuffle : PlayOrder::Sequential;
  def.filler_seconds = static_cast<std::int64_t>(break_spin_.get_value_as_int()) * 60;
  if (music_) {
    def.break_every_seconds = static_cast<std::int64_t>(break_every_spin_.get_value_as_int()) * 60;
  }
  return def;
}

void VirtualWizard::build_preview() {
  const auto def = make_def();
  std::string key;
  for (const auto& s : def.sources) {
    key += std::string(to_string(s.kind)) + ":" + s.id + "\n";
  }
  if (key == preview_key_ && !pool_.empty()) {
    on_preview(preview_request_, pool_, "");  // only the order or breaks changed
    return;
  }
  preview_key_ = key;
  pool_.clear();
  preview_loading_ = true;
  const int request = ++preview_request_;
  for (auto* child : preview_list_.get_children()) {
    preview_list_.remove(*child);  // managed rows are freed by GTK
  }
  if (!source_) {
    return;
  }
  preview_summary_.set_text(std::string(music_ ? "Looking up songs in "
                                               : "Looking up episodes and runtimes in ") +
                            source_->service_name() + "\xe2\x80\xa6");
  TV_LOG_DEBUG(log::kVirtual, "Building the preview of '{}' from {} source(s)", def.name,
               def.sources.size());
  bg::run("wizard-pool", [life = life_, source = source_, def, request, this] {
    std::optional<std::vector<PoolItem>> pool;
    std::string error;
    try {
      pool = source->fetch_pool(def);  // logs the item count
    } catch (const std::exception& exc) {
      error = exc.what();
      TV_LOG_WARN(log::kVirtual, "Could not build the preview of '{}': {}", def.name, error);
    }
    bg::post(life, [this, request, pool = std::move(pool), error]() mutable {
      on_preview(request, std::move(pool), error);
    });
  });
}

void VirtualWizard::on_preview(int request, std::optional<std::vector<PoolItem>> pool,
                               const std::string& error) {
  if (request != preview_request_) {
    return;  // superseded
  }
  preview_loading_ = false;
  for (auto* child : preview_list_.get_children()) {
    preview_list_.remove(*child);  // managed rows are freed by GTK
  }
  if (!pool) {
    preview_key_.clear();
    preview_summary_.set_text("Could not read the library: " + error);
    update_buttons();
    return;
  }
  pool_ = std::move(*pool);
  if (pool_.empty()) {
    preview_summary_.set_text(
        "Nothing playable was found (items need a known running time). "
        "Go back and choose something else.");
    update_buttons();
    return;
  }
  std::int64_t total = 0;
  for (const auto& p : pool_) {
    total += p.runtime;
  }
  preview_summary_.set_text(std::to_string(pool_.size()) + (music_ ? " songs" : " programs") +
                            ", about " +
                            duration_text(total) +
                            " in all. Here is how the next few hours would look:");

  VirtualChannel sample;
  sample.def = make_def();
  sample.pool = pool_;
  const auto now = static_cast<std::int64_t>(std::time(nullptr));
  extend_schedule(sample, now + 6 * 3600, now);
  int shown = 0;
  for (const auto& e : sample.schedule) {
    if (shown++ >= 14) {
      break;
    }
    auto* row = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 12));
    row->set_margin_start(8);
    row->set_margin_end(8);
    row->set_margin_top(3);
    row->set_margin_bottom(3);
    auto* time = Gtk::manage(new Gtk::Label(format_clock(e.start), Gtk::ALIGN_END));
    time->set_width_chars(9);
    time->get_style_context()->add_class("dim-label");
    row->pack_start(*time, Gtk::PACK_SHRINK);
    auto* what = Gtk::manage(new Gtk::Label("", Gtk::ALIGN_START));
    what->set_ellipsize(Pango::ELLIPSIZE_END);
    if (e.filler) {
      what->set_markup(music_ ? "<i>\xe2\x80\x94 Station break \xe2\x80\x94</i>"
                              : "<i>\xe2\x80\x94 Coming up next \xe2\x80\x94</i>");
      what->get_style_context()->add_class("dim-label");
    } else {
      what->set_text(e.title + (e.episode_title.empty() ? "" : "  " + e.episode_title));
    }
    row->pack_start(*what, Gtk::PACK_EXPAND_WIDGET);
    preview_list_.append(*row);
  }
  preview_list_.show_all();
  update_buttons();
}

}  // namespace tv
