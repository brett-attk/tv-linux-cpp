#include "presenter/virtual_controller.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"
#include "presenter/virtual_card.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>

#include <glibmm/main.h>

namespace tv {
namespace {

std::int64_t system_clock() { return static_cast<std::int64_t>(std::time(nullptr)); }

constexpr const char* kComingUp = "Coming up next";

const PoolItem* pool_item(const VirtualChannel& ch, const std::string& id) {
  const auto it = std::find_if(ch.pool.begin(), ch.pool.end(),
                               [&](const PoolItem& p) { return p.id == id; });
  return it == ch.pool.end() ? nullptr : &*it;
}

}  // namespace

VirtualController::Deps VirtualController::default_deps() {
  Deps deps;
  deps.dir = Paths::virtual_dir();
  deps.clock = system_clock;
  return deps;
}

VirtualController::VirtualController(Deps deps) : deps_(std::move(deps)) {
  if (!deps_.clock) {
    deps_.clock = system_clock;
  }
  if (deps_.dir.empty()) {
    loaded_ = true;
  } else {
    bg::run("virtual-load", [life = life_, dir = deps_.dir, this] {
      const auto started = std::chrono::steady_clock::now();
      auto loaded = load_virtual_channels(dir);
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - started)
                          .count();
      if (!loaded.empty()) {
        TV_LOG_INFO(log::kVirtual, "Loaded {} virtual channel(s) in {} ms", loaded.size(),
                    static_cast<long long>(ms));
      }
      bg::post(life, [this, loaded = std::move(loaded)]() mutable { on_loaded(std::move(loaded)); });
    });
  }
  tick_ = Glib::signal_timeout().connect(
      [this] {
        on_tick();
        return true;
      },
      static_cast<unsigned int>(deps_.tick.count()));
}

void VirtualController::on_loaded(std::vector<VirtualChannel> loaded) {
  loaded_ = true;
  const auto now = deps_.clock();
  for (auto& ch : loaded) {
    const auto vid = ch.def.vid;
    if (forgotten_.count(vid) || channels_.count(vid)) {
      continue;  // removed, or created/edited, while the files were read
    }
    channels_.emplace(vid, std::move(ch));
    plan(vid, Replan::TopUp);
  }
  forgotten_.clear();
  housekeeping(now);
  apply();
  if (tuned_) {
    play_now();
  }
}

VirtualController::~VirtualController() {
  life_->end();
  tick_.disconnect();
  boundary_.disconnect();
  card_timer_.disconnect();
}

// ---- channels -------------------------------------------------------------------

void VirtualController::set_provider(ProviderPtr provider) {
  if (!provider) {
    return;
  }
  const auto kind = provider->kind();
  const auto old = providers_.find(kind);
  const bool was_signed_in = old != providers_.end() && old->second && old->second->signed_in();
  const bool now_signed_in = provider->signed_in();
  if (was_signed_in != now_signed_in) {
    TV_LOG_INFO(log::kVirtual, "{} {}; its channels {}", provider->service_name(),
                now_signed_in ? "signed in" : "signed out",
                now_signed_in ? "can play" : "show a sign-in card");
  }
  providers_[kind] = std::move(provider);
  last_attempt_.clear();
  housekeeping(deps_.clock());
  const auto* tuned = tuned_ ? tuned_channel() : nullptr;
  if (tuned && tuned->def.provider == kind &&
      (!was_signed_in || !now_signed_in || showing_ == Showing::Card)) {
    play_now();
  }
}

ProviderPtr VirtualController::provider(Provider kind) const {
  const auto it = providers_.find(kind);
  return it == providers_.end() ? nullptr : it->second;
}

bool VirtualController::signed_in(const VirtualChannelDef& def) const {
  const auto p = provider(def.provider);
  return p && p->signed_in();
}

std::string VirtualController::service_name(const VirtualChannelDef& def) const {
  return def.music() ? "Navidrome" : "Jellyfin";
}

std::string VirtualController::sign_in_hint(const VirtualChannelDef& def) const {
  return std::string("Settings \xe2\x86\x92 Manage Connections\xe2\x80\xa6 (") + service_name(def) +
         ")";
}

void VirtualController::set_channels(const std::vector<Channel>& channels) {
  rows_.clear();
  for (const auto& channel : channels) {
    if (is_virtual(channel)) {
      rows_[virtual_id(channel)] = channel.id;
    }
  }
  apply();
}

const VirtualChannel* VirtualController::find(const std::string& vid) const {
  const auto it = channels_.find(vid);
  return it == channels_.end() ? nullptr : &it->second;
}

void VirtualController::create(VirtualChannelDef def, std::vector<PoolItem> pool) {
  const auto now = deps_.clock();
  VirtualChannel ch;
  ch.def = std::move(def);
  if (ch.def.created == 0) {
    ch.def.created = now;
  }
  ch.pool = std::move(pool);
  ch.pool_updated = now;
  const auto vid = ch.def.vid;
  TV_LOG_INFO(log::kVirtual, "Created virtual channel '{}' ({} item(s), {} order)",
              ch.def.name, ch.pool.size(), to_string(ch.def.order));
  channels_[vid] = std::move(ch);
  save(vid);  // the definition now; the schedule once it is planned
  plan(vid, Replan::TopUp);
  apply();
}

void VirtualController::update(VirtualChannelDef def, std::vector<PoolItem> pool) {
  const auto it = channels_.find(def.vid);
  if (it == channels_.end()) {
    create(std::move(def), std::move(pool));
    return;
  }
  const auto now = deps_.clock();
  auto& ch = it->second;
  ch.def = std::move(def);
  ch.pool = std::move(pool);
  ch.pool_updated = now;
  TV_LOG_INFO(log::kVirtual, "Updated virtual channel '{}'; replanning from now on",
              ch.def.name);
  save(ch.def.vid);
  plan(ch.def.vid, Replan::FromNow);
  apply();
}

void VirtualController::rebuild(const std::string& vid) {
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  TV_LOG_INFO(log::kVirtual, "Rebuilding the schedule of '{}'", it->second.def.name);
  plan(vid, Replan::FromNow);  // with the pool we have; again once a fresh one arrives
  apply();
  if (signed_in(it->second.def)) {
    refresh_pool(vid, true);
  }
}

void VirtualController::forget(const std::string& vid) {
  if (tuned_vid_ == vid) {
    untune();
  }
  channels_.erase(vid);
  rows_.erase(vid);
  plan_gen_.erase(vid);  // a plan still running is dropped when it lands
  if (!loaded_) {
    forgotten_.insert(vid);
  }
  remove_file(vid);
  TV_LOG_INFO(log::kVirtual, "Removed virtual channel {}", vid);
}

std::vector<GuideProgram> VirtualController::programs(const std::string& vid,
                                                      std::int64_t from,
                                                      std::int64_t to) const {
  const auto* ch = find(vid);
  return ch ? virtual_programs(*ch, from, to) : std::vector<GuideProgram>{};
}

// ---- upkeep ----------------------------------------------------------------------

void VirtualController::on_tick() {
  const auto now = deps_.clock();
  housekeeping(now);
  if (tuned_) {
    if (now < entry_start_ || (entry_end_ > 0 && now >= entry_end_)) {
      play_now();  // timer missed (suspend) or the clock jumped
    } else if (showing_ == Showing::Item) {
      check_drift(deps_.max_drift);
    }
  }
  apply();
}

void VirtualController::housekeeping(std::int64_t now) {
  if (!loaded_) {
    return;
  }
  for (auto& [vid, ch] : channels_) {
    plan(vid, Replan::TopUp);  // a cheap check; plans in the background when due
    if (signed_in(ch.def) && (ch.pool.empty() || now - ch.pool_updated >= kPoolRefreshInterval)) {
      const auto attempt = last_attempt_.find(vid);
      if (attempt == last_attempt_.end() || now - attempt->second >= deps_.retry_seconds) {
        refresh_pool(vid, false);
      }
    }
  }
}

void VirtualController::refresh_pool(const std::string& vid, bool rebuild_after) {
  if (rebuild_after) {
    rebuild_pending_.insert(vid);
  }
  const auto it = channels_.find(vid);
  if (it == channels_.end() || refreshing_.count(vid)) {
    return;
  }
  auto source = provider(it->second.def.provider);
  if (!source) {
    return;
  }
  refreshing_.insert(vid);
  last_attempt_[vid] = deps_.clock();
  TV_LOG_DEBUG(log::kVirtual, "Refreshing the items of '{}' from {}", it->second.def.name,
               source->service_name());
  bg::run("virtual-pool", [life = life_, source, def = it->second.def, vid, this] {
    std::optional<std::vector<PoolItem>> pool;
    bool unauthorized = false;
    try {
      pool = source->fetch_pool(def);
    } catch (const ProviderError& exc) {
      unauthorized = exc.unauthorized();
      TV_LOG_WARN(log::kVirtual, "Could not refresh '{}': {}", def.name, exc.what());
    } catch (const std::exception& exc) {
      TV_LOG_WARN(log::kVirtual, "Could not refresh '{}': {}", def.name, log::describe(exc));
    }
    bg::post(life, [this, vid, pool = std::move(pool), unauthorized]() mutable {
      on_pool(vid, std::move(pool), unauthorized);
    });
  });
}

void VirtualController::on_pool(const std::string& vid,
                                std::optional<std::vector<PoolItem>> pool,
                                bool unauthorized) {
  refreshing_.erase(vid);
  const bool rebuild = rebuild_pending_.erase(vid) > 0;
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  auto& ch = it->second;
  const auto now = deps_.clock();
  if (!pool) {
    if (unauthorized && tuned_vid_ == vid && showing_ == Showing::Card) {
      show_sign_in(ch.def);
    }
    return;
  }
  if (pool->empty() && !ch.pool.empty()) {
    // An empty answer is more likely a library hiccup than a deliberate change.
    TV_LOG_WARN(log::kVirtual, "{} returned no items for '{}'; keeping the old list",
                service_name(ch.def), ch.def.name);
    ch.pool_updated = now;
    save(vid);
    return;
  }
  const bool was_empty = ch.pool.empty();
  std::set<std::string> before, after;
  for (const auto& item : ch.pool) {
    before.insert(item.id);
  }
  for (const auto& item : *pool) {
    after.insert(item.id);
  }
  const bool library_changed = before != after;
  ch.pool = std::move(*pool);
  ch.pool_updated = now;
  TV_LOG_INFO(log::kVirtual, "'{}' now has {} item(s)", ch.def.name, ch.pool.size());
  if (rebuild) {
    plan(vid, Replan::FromNow);
  } else if (library_changed && !was_empty) {
    // Keep the coming week; replan the rest so new episodes appear and
    // removed ones stop being scheduled.
    TV_LOG_INFO(log::kVirtual, "Library changed for '{}'; replanning after {}", ch.def.name,
                format_clock(now + kSchedulePinned));
    plan(vid, Replan::AfterPinned);
  } else {
    plan(vid, Replan::TopUp);
  }
  if (!planning(vid)) {
    save(vid);  // the new pool; a plan saves when it lands
  }
  apply();
  if (tuned_vid_ == vid && (was_empty || showing_ == Showing::Card)) {
    play_now();
  }
}

void VirtualController::plan(const std::string& vid, Replan how) {
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  auto& ch = it->second;
  const auto now = deps_.clock();
  prune_schedule(ch, now);
  if (how == Replan::TopUp && (planning(vid) || !schedule_due(ch, now))) {
    return;
  }
  std::optional<std::int64_t> from;
  if (how == Replan::FromNow) {
    from = now;
  } else if (how == Replan::AfterPinned) {
    from = now + kSchedulePinned;
  }
  auto snapshot = plan_snapshot(ch, from);
  const auto gen = plan_gen_[vid] = ++next_plan_;
  bg::run("virtual-plan", [life = life_, this, vid, gen, how, from, now,
                           snapshot = std::move(snapshot)]() mutable {
    const auto started = std::chrono::steady_clock::now();
    auto& planned = snapshot.channel;
    if (from) {
      truncate_schedule(planned, *from);
      extend_schedule(planned, now + schedule_horizon(planned.def), now);
    }
    if (how != Replan::FromNow) {
      update_schedule(planned, now);
    }
    TV_LOG_DEBUG(log::kVirtual, "Planned '{}' ({} new entries) in {} ms", planned.def.name,
                 planned.schedule.size(),
                 static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - started)
                                            .count()));
    bg::post(life, [this, vid, gen, snapshot = std::move(snapshot)]() mutable {
      on_planned(vid, gen, std::move(snapshot));
    });
  });
}

void VirtualController::on_planned(const std::string& vid, std::uint64_t gen,
                                   PlanSnapshot done) {
  const auto pending = plan_gen_.find(vid);
  if (pending == plan_gen_.end() || pending->second != gen) {
    TV_LOG_TRACE(log::kVirtual, "Dropped an outdated plan of {}", vid);
    return;  // superseded by a newer plan, or the channel was removed
  }
  plan_gen_.erase(pending);
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  apply_plan(it->second, std::move(done));
  save(vid);
  apply();
  if (tuned_vid_ == vid && showing_ != Showing::Item) {
    play_now();  // was standing by (or on a card) for this plan
  }
}

void VirtualController::save(const std::string& vid) {
  if (deps_.dir.empty()) {
    return;
  }
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  // The copy (a few ms for a year of entries) is the only UI-thread cost;
  // saves happen about once a day per channel (when a plan lands).
  writer_.write(vid, "virtual channel '" + it->second.def.name + "'",
                [dir = deps_.dir, snapshot = it->second] {
                  save_virtual_channel(snapshot, dir);
                  TV_LOG_DEBUG(log::kVirtual, "Saved '{}' ({} schedule entries)",
                               snapshot.def.name, snapshot.schedule.size());
                });
}

void VirtualController::remove_file(const std::string& vid) {
  if (deps_.dir.empty()) {
    return;
  }
  // Same key as save(): a slow save still queued can never bring it back.
  writer_.write(vid, "removal of virtual channel " + vid,
                [vid, dir = deps_.dir] { remove_virtual_channel(vid, dir); });
}

void VirtualController::apply() {
  const auto now = deps_.clock();
  if (deps_.show_channel) {
    for (const auto& [vid, row] : rows_) {
      const auto* ch = find(vid);
      if (!ch && !loaded_) {
        deps_.show_channel(row, "Loading schedule\xe2\x80\xa6", "");
        continue;
      }
      if (!ch) {
        deps_.show_channel(row, "Schedule missing \xe2\x80\x94 use Edit\xe2\x80\xa6",
                           "This virtual channel's schedule file is missing.");
        continue;
      }
      const auto info = virtual_now_next(*ch, now);
      std::string line = format_now_line(info);
      if (line.empty() && planning(vid)) {
        line = "Planning the schedule\xe2\x80\xa6";
      } else if (line.empty() && ch->pool.empty()) {
        line = signed_in(ch->def) ? "No playable items" : "Sign in to " + service_name(ch->def);
      }
      deps_.show_channel(row, line, format_guide_tooltip(info));
    }
  }
  if (deps_.show_playing && tuned_) {
    const auto* ch = find(tuned_vid_);
    deps_.show_playing(ch ? format_guide_tooltip(virtual_now_next(*ch, now))
                          : std::string());
  }
}

// ---- tuner --------------------------------------------------------------------------

VirtualChannel* VirtualController::tuned_channel() {
  const auto it = channels_.find(tuned_vid_);
  return it == channels_.end() ? nullptr : &it->second;
}

void VirtualController::tune(const Channel& channel) {
  tuned_ = channel;
  tuned_vid_ = virtual_id(channel);
  TV_LOG_INFO(log::kVirtual, "Tuned to virtual channel '{}'", channel.name);
  if (!loaded_) {
    TV_LOG_DEBUG(log::kVirtual, "Waiting for the channel files before playing");
    return;  // on_loaded() plays it
  }
  play_now();
}

void VirtualController::untune() {
  if (!tuned_) {
    return;
  }
  TV_LOG_DEBUG(log::kVirtual, "Untuned virtual channel '{}'", tuned_->name);
  tuned_.reset();
  tuned_vid_.clear();
  showing_ = Showing::Nothing;
  track_card_ = false;
  entry_start_ = entry_end_ = 0;
  item_id_.clear();
  boundary_.disconnect();
  card_timer_.disconnect();
}

void VirtualController::play_now() {
  boundary_.disconnect();
  if (!tuned_) {
    return;
  }
  const auto now = deps_.clock();
  auto* ch = tuned_channel();
  entry_start_ = now;
  entry_end_ = 0;
  item_id_.clear();
  track_card_ = false;
  if (!ch) {
    show_card("Off the air", "This channel's schedule is missing. Use Edit\xe2\x80\xa6", false);
    entry_end_ = now + 60;
    schedule_boundary(entry_end_);
    return;
  }
  plan(tuned_vid_, Replan::TopUp);  // when due; never on this thread
  const int i = entry_at(ch->schedule, now);
  if (i < 0 && planning(tuned_vid_)) {
    show_card("Please stand by", "Planning the schedule\xe2\x80\xa6", false);
    entry_end_ = now + 60;  // on_planned() tunes in as soon as the plan lands
    schedule_boundary(entry_end_);
    apply();
    return;
  }
  if (i < 0) {
    show_card("Off the air",
              ch->pool.empty() ? (signed_in(ch->def) ? "Nothing to show yet. Try Rebuild Schedule."
                                                     : "Sign in under " + sign_in_hint(ch->def))
                               : "Back soon.",
              false);
    entry_end_ = now + 60;
    schedule_boundary(entry_end_);
    apply();
    return;
  }
  const auto& entry = ch->schedule[static_cast<std::size_t>(i)];
  entry_start_ = entry.start;
  entry_end_ = entry.end;
  const auto source = provider(ch->def.provider);
  if (entry.filler) {
    show_break();
  } else if (!source || !source->signed_in()) {
    show_sign_in(ch->def);
  } else {
    PoolItem target;
    if (const auto* known = pool_item(*ch, entry.item_id)) {
      target = *known;
    } else {
      target.id = entry.item_id;  // dropped from the library since; try anyway
    }
    auto request = source->media(target);
    PlayOptions options;
    options.live = true;
    options.headers = std::move(request.headers);
    options.cover_url = std::move(request.cover_url);
    const double offset = static_cast<double>(now - entry.start);
    if (offset >= 1.0) {
      options.start = offset;
    }
    card_timer_.disconnect();
    showing_ = Showing::Item;
    item_id_ = entry.item_id;
    TV_LOG_INFO(log::kVirtual, "On air: {}{} ({} s in)", entry.title,
                entry.episode_title.empty() ? "" : " " + entry.episode_title,
                static_cast<long long>(offset));
    gen_ = deps_.play ? deps_.play(request.url, options) : 0;
    if (ch->def.music()) {
      track_card_ = true;
      update_track();
      card_timer_ = Glib::signal_timeout().connect(
          [this] {
            update_track();
            return true;
          },
          1000);
    }
  }
  schedule_boundary(entry_end_);
  apply();
}

void VirtualController::schedule_boundary(std::int64_t at) {
  boundary_.disconnect();
  const auto now = deps_.clock();
  const auto ms = std::max<std::int64_t>(200, (at - now) * 1000 + 50);
  boundary_ = Glib::signal_timeout().connect(
      [this] {
        play_now();
        return false;
      },
      static_cast<unsigned int>(std::min<std::int64_t>(ms, 24LL * 3600 * 1000)));
}

void VirtualController::show_card(const std::string& headline, const std::string& detail,
                                  bool countdown) {
  if (countdown) {
    TV_LOG_DEBUG(log::kVirtual, "Break until {}", format_clock(entry_end_));
  } else if (showing_ != Showing::Card || headline != card_headline_ || detail != card_detail_) {
    TV_LOG_INFO(log::kVirtual, "Showing '{}' card{}{}", headline, detail.empty() ? "" : ": ",
                detail);
  }
  showing_ = Showing::Card;
  item_id_.clear();
  track_card_ = false;
  card_headline_ = headline;
  card_detail_ = detail;
  countdown_ = countdown;
  if (deps_.show_card) {
    gen_ = deps_.show_card(card_text());
  }
  card_timer_.disconnect();
  if (countdown) {
    card_timer_ = Glib::signal_timeout().connect(
        [this] {
          update_card();
          return true;
        },
        1000);
  }
}

void VirtualController::show_break() {
  const auto* ch = tuned_channel();
  if (ch && ch->def.music()) {
    // Station ID: the channel's name, then what plays next.
    show_card(ch->def.name, "", true);
  } else {
    show_card(kComingUp, "", true);
  }
}

void VirtualController::show_sign_in(const VirtualChannelDef& def) {
  show_card("Sign in to " + service_name(def), sign_in_hint(def), false);
}

void VirtualController::update_track() {
  if (!track_card_ || showing_ != Showing::Item || !deps_.show_overlay) {
    return;
  }
  deps_.show_overlay(track_text());
}

std::string VirtualController::track_text() const {
  TrackCard card;
  const auto it = channels_.find(tuned_vid_);
  if (it == channels_.end()) {
    return {};
  }
  const auto& sched = it->second.schedule;
  const int i = entry_at(sched, entry_start_);
  if (i >= 0) {
    const auto& entry = sched[static_cast<std::size_t>(i)];
    card.title = entry.title;
    card.subtitle = entry.episode_title;
    card.duration = entry.end - entry.start;
    for (std::size_t j = static_cast<std::size_t>(i) + 1;
         j < sched.size() && card.up_next.size() < 3; ++j) {
      if (!sched[j].filler) {
        card.up_next.push_back({sched[j].title, sched[j].episode_title});
      }
    }
  }
  card.elapsed = deps_.clock() - entry_start_;
  if (tuned_) {
    card.channel_name = tuned_->name;
  }
  return render_track_card(card);
}

void VirtualController::update_card() {
  if (showing_ != Showing::Card || !deps_.show_card) {
    return;
  }
  gen_ = deps_.show_card(card_text());
}

std::string VirtualController::card_text() const {
  CardInfo card;
  card.headline = card_headline_;
  card.detail = card_detail_;
  if (countdown_) {
    if (const auto it = channels_.find(tuned_vid_); it != channels_.end()) {
      const auto& sched = it->second.schedule;
      if (const auto* next = next_item(sched, entry_at(sched, entry_start_))) {
        card.next = CardInfo::Next{next->title, next->episode_title, next->start};
      }
    }
    if (entry_end_ > 0) {
      card.remaining = entry_end_ - deps_.clock();
    }
  }
  if (tuned_) {
    card.channel_name = tuned_->name;
  }
  return render_card(card);
}

void VirtualController::on_media_event(const MediaEvent& event) {
  if (!tuned_ || event.gen != gen_ || showing_ != Showing::Item) {
    return;
  }
  switch (event.kind) {
    case MediaEvent::Kind::Loaded:
      check_drift(2.0);  // make up for the time it took to open
      break;
    case MediaEvent::Kind::Ended:
      if (deps_.clock() < entry_end_ - 1) {
        TV_LOG_DEBUG(log::kVirtual, "Item ended {} s early; showing the break card",
                     entry_end_ - deps_.clock());
        show_break();
      }
      break;
    case MediaEvent::Kind::Failed: {
      TV_LOG_WARN(log::kVirtual, "Could not play {}: {}", item_id_, event.message);
      const auto item = item_id_;
      show_card("Please stand by", "We're having trouble playing this program.", false);
      diagnose_failure(item);
      break;
    }
  }
}

void VirtualController::check_drift(double tolerance) {
  if (!deps_.query_position || !deps_.seek) {
    return;
  }
  deps_.query_position([life = life_, gen = gen_, tolerance, this](std::optional<double> pos) {
    bg::post(life, [this, gen, pos, tolerance] {
      if (!pos || gen != gen_ || showing_ != Showing::Item) {
        return;
      }
      const double expected = static_cast<double>(deps_.clock() - entry_start_);
      if (std::fabs(*pos - expected) > tolerance) {
        TV_LOG_DEBUG(log::kVirtual, "Playback at {:.1f} s, schedule says {:.0f} s; catching up",
                     *pos, expected);
        deps_.seek(expected);
      }
    });
  });
}

void VirtualController::diagnose_failure(const std::string& item_id) {
  const auto* ch = tuned_channel();
  if (!ch || item_id.empty()) {
    return;
  }
  auto source = provider(ch->def.provider);
  if (!source) {
    return;
  }
  bg::run("virtual-check", [life = life_, source, item_id, def = ch->def, gen = gen_, this] {
    const auto status = source->check_item(item_id);
    bg::post(life, [this, status, gen, def] {
      if (gen != gen_ || showing_ != Showing::Card) {
        return;
      }
      switch (status) {
        case ItemStatus::Unauthorized:
          show_sign_in(def);
          break;
        case ItemStatus::Unreachable:
          show_card("Off the air", "Can't reach the " + service_name(def) + " server.", false);
          break;
        case ItemStatus::Missing:
          show_card("Please stand by", "This program is no longer in the library.", false);
          break;
        case ItemStatus::Ok:
        case ItemStatus::Error:
          break;
      }
    });
  });
}

}  // namespace tv
