#include "presenter/virtual_controller.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>

#include <glibmm/main.h>

namespace tv {
namespace {

std::int64_t system_clock() { return static_cast<std::int64_t>(std::time(nullptr)); }

/** Text that is safe inside an ASS card. */
std::string esc(const std::string& text) {
  std::string out;
  for (const char c : text) {
    if (c == '{') {
      out.push_back('(');
    } else if (c == '}') {
      out.push_back(')');
    } else if (c == '\\') {
      out.push_back('/');
    } else if (c == '\n' || c == '\r') {
      out.push_back(' ');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

std::string upper(std::string text) {
  for (char& c : text) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return text;
}

std::string mm_ss(std::int64_t seconds) {
  seconds = std::max<std::int64_t>(0, seconds);
  const auto s = seconds % 60;
  return std::to_string(seconds / 60) + (s < 10 ? ":0" : ":") + std::to_string(s);
}

constexpr const char* kComingUp = "Coming up next";

}  // namespace

VirtualController::Deps VirtualController::default_deps() {
  Deps deps;
  deps.dir = Paths::virtual_dir();
  deps.clock = system_clock;
  deps.fetch_pool = [](const VirtualChannelDef& def, const JellyfinAuth& auth) {
    const JellyfinClient client(auth);
    return build_pool(def, client);
  };
  deps.check_item = [](const std::string& item_id, const JellyfinAuth& auth) {
    try {
      const JellyfinClient client(auth);
      return client.items_by_id({item_id}).empty() ? ItemStatus::Missing : ItemStatus::Ok;
    } catch (const JellyfinError& exc) {
      if (exc.unauthorized()) {
        return ItemStatus::Unauthorized;
      }
      return exc.connectivity() ? ItemStatus::Unreachable : ItemStatus::Error;
    }
  };
  return deps;
}

VirtualController::VirtualController(Deps deps) : deps_(std::move(deps)) {
  if (!deps_.clock) {
    deps_.clock = system_clock;
  }
  if (!deps_.dir.empty()) {
    for (auto& ch : load_virtual_channels(deps_.dir)) {
      const auto vid = ch.def.vid;
      channels_.emplace(vid, std::move(ch));
    }
    if (!channels_.empty()) {
      TV_LOG_INFO(log::kVirtual, "Loaded {} virtual channel(s)", channels_.size());
    }
  }
  const auto now = deps_.clock();
  for (auto& [vid, ch] : channels_) {
    if (update_schedule(ch, now)) {
      save(vid);
    }
  }
  tick_ = Glib::signal_timeout().connect(
      [this] {
        on_tick();
        return true;
      },
      static_cast<unsigned int>(deps_.tick.count()));
}

VirtualController::~VirtualController() {
  life_->end();
  tick_.disconnect();
  boundary_.disconnect();
  card_timer_.disconnect();
}

// ---- channels -------------------------------------------------------------------

void VirtualController::set_auth(JellyfinAuth auth) {
  const bool was_signed_in = auth_.signed_in();
  auth_ = std::move(auth);
  last_attempt_.clear();
  housekeeping(deps_.clock());
  if (tuned_ && (!was_signed_in || !auth_.signed_in() || showing_ == Showing::Card)) {
    play_now();
  }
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
  update_schedule(ch, now);
  const auto vid = ch.def.vid;
  TV_LOG_INFO(log::kVirtual, "Created virtual channel '{}' ({} item(s), {} order)",
              ch.def.name, ch.pool.size(), to_string(ch.def.order));
  channels_[vid] = std::move(ch);
  save(vid);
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
  truncate_schedule(ch, now);
  extend_schedule(ch, now + kScheduleHorizon, now);
  TV_LOG_INFO(log::kVirtual, "Updated virtual channel '{}'; replanned from now on",
              ch.def.name);
  save(ch.def.vid);
  apply();
}

void VirtualController::rebuild(const std::string& vid) {
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  TV_LOG_INFO(log::kVirtual, "Rebuilding the schedule of '{}'", it->second.def.name);
  const auto now = deps_.clock();
  truncate_schedule(it->second, now);
  extend_schedule(it->second, now + kScheduleHorizon, now);  // with the pool we have
  save(vid);
  apply();
  if (auth_.signed_in()) {
    refresh_pool(vid, true);
  }
}

void VirtualController::forget(const std::string& vid) {
  if (tuned_vid_ == vid) {
    untune();
  }
  channels_.erase(vid);
  rows_.erase(vid);
  if (!deps_.dir.empty()) {
    remove_virtual_channel(vid, deps_.dir);
  }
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
  for (auto& [vid, ch] : channels_) {
    if (update_schedule(ch, now)) {
      save(vid);
    }
    if (auth_.signed_in() && (ch.pool.empty() || now - ch.pool_updated >= kPoolRefreshInterval)) {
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
  if (!deps_.fetch_pool || refreshing_.count(vid)) {
    return;
  }
  const auto it = channels_.find(vid);
  if (it == channels_.end()) {
    return;
  }
  refreshing_.insert(vid);
  last_attempt_[vid] = deps_.clock();
  TV_LOG_DEBUG(log::kVirtual, "Refreshing the items of '{}' from Jellyfin",
               it->second.def.name);
  bg::run("virtual-pool", [life = life_, fetch = deps_.fetch_pool, def = it->second.def,
                           auth = auth_, vid, this] {
    std::optional<std::vector<PoolItem>> pool;
    bool unauthorized = false;
    try {
      pool = fetch(def, auth);
    } catch (const JellyfinError& exc) {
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
      show_card("Sign in to Jellyfin", "Settings \xe2\x86\x92 Jellyfin Server\xe2\x80\xa6", false);
    }
    return;
  }
  if (pool->empty() && !ch.pool.empty()) {
    // An empty answer is more likely a library hiccup than a deliberate change.
    TV_LOG_WARN(log::kVirtual, "Jellyfin returned no items for '{}'; keeping the old list",
                ch.def.name);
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
  if (rebuild) {
    truncate_schedule(ch, now);
    extend_schedule(ch, now + kScheduleHorizon, now);
  } else {
    if (library_changed && !was_empty) {
      // Keep the coming week; replan the rest so new episodes appear and
      // removed ones stop being scheduled.
      TV_LOG_INFO(log::kVirtual, "Library changed for '{}'; replanning after {}", ch.def.name,
                  format_clock(now + kSchedulePinned));
      truncate_schedule(ch, now + kSchedulePinned);
      extend_schedule(ch, now + kScheduleHorizon, now);
    }
    update_schedule(ch, now);
  }
  TV_LOG_INFO(log::kVirtual, "'{}' now has {} item(s)", ch.def.name, ch.pool.size());
  save(vid);
  apply();
  if (tuned_vid_ == vid && (was_empty || showing_ == Showing::Card)) {
    play_now();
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
  bg::run("virtual-save", [dir = deps_.dir, snapshot = it->second] {
    try {
      save_virtual_channel(snapshot, dir);
    } catch (const std::exception& exc) {
      TV_LOG_ERROR(log::kVirtual, "Could not save virtual channel '{}': {}", snapshot.def.name,
                   log::describe(exc));
    }
  });
}

void VirtualController::apply() {
  const auto now = deps_.clock();
  if (deps_.show_channel) {
    for (const auto& [vid, row] : rows_) {
      const auto* ch = find(vid);
      if (!ch) {
        deps_.show_channel(row, "Schedule missing \xe2\x80\x94 use Edit\xe2\x80\xa6",
                           "This virtual channel's schedule file is missing.");
        continue;
      }
      const auto info = virtual_now_next(*ch, now);
      std::string line = format_now_line(info);
      if (line.empty() && ch->pool.empty()) {
        line = auth_.signed_in() ? "No playable items" : "Sign in to Jellyfin";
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
  play_now();
}

void VirtualController::untune() {
  if (!tuned_) {
    return;
  }
  tuned_.reset();
  tuned_vid_.clear();
  showing_ = Showing::Nothing;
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
  if (!ch) {
    show_card("Off the air", "This channel's schedule is missing. Use Edit\xe2\x80\xa6", false);
    entry_end_ = now + 60;
    schedule_boundary(entry_end_);
    return;
  }
  if (update_schedule(*ch, now)) {
    save(tuned_vid_);
  }
  const int i = entry_at(ch->schedule, now);
  if (i < 0) {
    show_card("Off the air",
              ch->pool.empty() ? (auth_.signed_in() ? "Nothing to show yet. Try Rebuild Schedule."
                                                    : "Sign in under Settings \xe2\x86\x92 "
                                                      "Jellyfin Server\xe2\x80\xa6")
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
  if (entry.filler) {
    show_card(kComingUp, "", true);
  } else if (!auth_.signed_in()) {
    show_card("Sign in to Jellyfin", "Settings \xe2\x86\x92 Jellyfin Server\xe2\x80\xa6", false);
  } else {
    const JellyfinClient client(auth_);
    PlayOptions options;
    options.live = true;
    options.headers = client.stream_headers();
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
    gen_ = deps_.play ? deps_.play(client.stream_url(entry.item_id), options) : 0;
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
  showing_ = Showing::Card;
  item_id_.clear();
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

void VirtualController::update_card() {
  if (showing_ != Showing::Card || !deps_.show_card) {
    return;
  }
  gen_ = deps_.show_card(card_text());
}

namespace {

// Card layout, in the 1280x720 overlay space: a dark, see-through panel over
// the snow, with the channel name and countdown in its footer.
constexpr int kPanelLeft = 190, kPanelRight = 1090, kPanelTop = 190, kPanelBottom = 490;
constexpr int kPanelRadius = 18;

std::string panel_shape() {
  const int l = kPanelLeft, r = kPanelRight, t = kPanelTop, b = kPanelBottom;
  const int k = kPanelRadius;
  auto n = [](int v) { return std::to_string(v); };
  // A rounded rectangle; the corners are quadratic-ish bezier curves.
  return "m " + n(l + k) + " " + n(t) + " l " + n(r - k) + " " + n(t) + " b " + n(r) + " " +
         n(t) + " " + n(r) + " " + n(t) + " " + n(r) + " " + n(t + k) + " l " + n(r) + " " +
         n(b - k) + " b " + n(r) + " " + n(b) + " " + n(r) + " " + n(b) + " " + n(r - k) + " " +
         n(b) + " l " + n(l + k) + " " + n(b) + " b " + n(l) + " " + n(b) + " " + n(l) + " " +
         n(b) + " " + n(l) + " " + n(b - k) + " l " + n(l) + " " + n(t + k) + " b " + n(l) +
         " " + n(t) + " " + n(l) + " " + n(t) + " " + n(l + k) + " " + n(t);
}

/** Title size that keeps long titles inside the panel. */
int title_size(const std::string& title) {
  constexpr std::size_t kFits = 26;  // characters that fit at full size
  const std::size_t len = std::max<std::size_t>(title.size(), 1);
  if (len <= kFits) {
    return 56;
  }
  return std::max(30, static_cast<int>(56 * kFits / len));
}

}  // namespace

std::string VirtualController::card_text() const {
  const auto now = deps_.clock();
  // Panel: black at ~75% opacity (alpha &H40&), with a faint light edge.
  std::string text = "{\\an7\\pos(0,0)\\p1\\bord1.5\\shad0\\1c&H101010&\\1a&H40&"
                     "\\3c&HFFFFFF&\\3a&HC0&}" +
                     panel_shape() + "{\\p0}";
  text += "\n{\\an5\\pos(640,322)\\bord0\\shad0\\q2\\fs30\\1c&HBBBBBB&}" +
          esc(upper(card_headline_));
  const ScheduleEntry* next = nullptr;
  if (countdown_) {
    if (const auto it = channels_.find(tuned_vid_); it != channels_.end()) {
      next = next_item(it->second.schedule, entry_at(it->second.schedule, entry_start_));
    }
  }
  if (next) {
    text += "\\N{\\fs" + std::to_string(title_size(next->title)) + "\\b1\\1c&HFFFFFF&}" +
            esc(next->title) + "{\\b0}";
    if (!next->episode_title.empty()) {
      text += "\\N{\\fs34}" + esc(next->episode_title);
    }
    text += "\\N{\\fs28\\1c&HBBBBBB&}at " + format_clock(next->start);
  } else if (!card_detail_.empty()) {
    text += "\\N{\\fs34\\1c&HFFFFFF&}" + esc(card_detail_);
  }
  const std::string footer_y = std::to_string(kPanelBottom - 22);
  if (tuned_) {
    text += "\n{\\an1\\pos(" + std::to_string(kPanelLeft + 30) + "," + footer_y +
            ")\\bord0\\shad0\\fs24\\1c&HA0A0A0&}" + esc(tuned_->name);
  }
  if (countdown_ && entry_end_ > 0) {
    text += "\n{\\an3\\pos(" + std::to_string(kPanelRight - 30) + "," + footer_y +
            ")\\bord0\\shad0\\fs24\\1c&HA0A0A0&}" + mm_ss(entry_end_ - now);
  }
  return text;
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
        show_card(kComingUp, "", true);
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
  if (!deps_.check_item || item_id.empty()) {
    return;
  }
  bg::run("virtual-check", [life = life_, check = deps_.check_item, auth = auth_, item_id,
                            gen = gen_, this] {
    const auto status = check(item_id, auth);
    bg::post(life, [this, status, gen] {
      if (gen != gen_ || showing_ != Showing::Card) {
        return;
      }
      switch (status) {
        case ItemStatus::Unauthorized:
          show_card("Sign in to Jellyfin", "Settings \xe2\x86\x92 Jellyfin Server\xe2\x80\xa6",
                    false);
          break;
        case ItemStatus::Unreachable:
          show_card("Off the air", "Can't reach the Jellyfin server.", false);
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
