#include "model/virtual_channel.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"
#include "model/jellyfin.hpp"
#include "model/persist.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <random>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

namespace tv {
namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

constexpr int kFileVersion = 1;

/** splitmix64: small, fast and identical everywhere (unlike std distributions). */
struct SplitMix {
  std::uint64_t state;
  std::uint64_t next() {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  std::size_t below(std::size_t n) { return static_cast<std::size_t>(next() % n); }
};

std::optional<SourceKind> source_kind(const std::string& s) {
  for (auto k : {SourceKind::Genre, SourceKind::Series, SourceKind::Movie, SourceKind::Collection,
                 SourceKind::Artist, SourceKind::Album, SourceKind::Playlist}) {
    if (s == to_string(k)) {
      return k;
    }
  }
  return std::nullopt;
}

std::string str(const json& obj, const char* key) {
  const auto it = obj.find(key);
  return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

template <typename T>
T num(const json& obj, const char* key, T fallback) {
  const auto it = obj.find(key);
  return it != obj.end() && it->is_number() ? it->get<T>() : fallback;
}

json to_json(const VirtualChannel& ch) {
  json sources = json::array();
  for (const auto& s : ch.def.sources) {
    sources.push_back({{"kind", to_string(s.kind)}, {"id", s.id}, {"label", s.label}});
  }
  json pool = json::array();
  for (const auto& p : ch.pool) {
    json item{{"id", p.id}, {"title", p.title}, {"runtime", p.runtime}};
    if (!p.episode_title.empty()) {
      item["episode"] = p.episode_title;
    }
    if (!p.series_id.empty()) {
      item["series_id"] = p.series_id;
      item["season"] = p.season;
      item["number"] = p.episode;
    }
    if (!p.overview.empty()) {
      item["overview"] = p.overview;
    }
    if (!p.art_id.empty()) {
      item["art"] = p.art_id;
    }
    pool.push_back(std::move(item));
  }
  json schedule = json::array();
  for (const auto& e : ch.schedule) {
    json entry{{"start", e.start}, {"end", e.end}};
    if (e.filler) {
      entry["filler"] = true;
    } else {
      entry["item_id"] = e.item_id;
      entry["title"] = e.title;
      if (!e.episode_title.empty()) {
        entry["episode"] = e.episode_title;
      }
    }
    schedule.push_back(std::move(entry));
  }
  return json{
      {"version", kFileVersion},
      {"id", ch.def.vid},
      {"name", ch.def.name},
      {"sources", std::move(sources)},
      {"order", to_string(ch.def.order)},
      {"seed", ch.def.seed},
      {"provider", to_string(ch.def.provider)},
      {"filler_seconds", ch.def.filler_seconds},
      {"break_every_seconds", ch.def.break_every_seconds},
      {"created", ch.def.created},
      {"pool_updated", ch.pool_updated},
      {"pool", std::move(pool)},
      {"cursor",
       {{"round", ch.cursor.round},
        {"index", ch.cursor.index},
        {"last_item_id", ch.cursor.last_item_id},
        {"round_avoid", ch.cursor.round_avoid},
        {"since_break", ch.cursor.since_break}}},
      {"schedule", std::move(schedule)},
  };
}

VirtualChannel from_json(const json& data) {
  VirtualChannel ch;
  ch.def.vid = str(data, "id");
  ch.def.name = str(data, "name");
  ch.def.order = str(data, "order") == to_string(PlayOrder::Shuffle) ? PlayOrder::Shuffle
                                                                     : PlayOrder::Sequential;
  ch.def.seed = num<std::uint64_t>(data, "seed", 0);
  // Files from before music channels have no provider: they are Jellyfin.
  ch.def.provider = str(data, "provider") == to_string(Provider::Navidrome) ? Provider::Navidrome
                                                                            : Provider::Jellyfin;
  ch.def.break_every_seconds =
      std::max<std::int64_t>(0, num<std::int64_t>(data, "break_every_seconds", 0));
  ch.def.filler_seconds =
      std::max<std::int64_t>(0, num<std::int64_t>(data, "filler_seconds", kDefaultFillerSeconds));
  ch.def.created = num<std::int64_t>(data, "created", 0);
  ch.pool_updated = num<std::int64_t>(data, "pool_updated", 0);
  if (const auto it = data.find("sources"); it != data.end() && it->is_array()) {
    for (const auto& s : *it) {
      if (!s.is_object()) {
        continue;
      }
      const auto kind = source_kind(str(s, "kind"));
      if (kind && !str(s, "id").empty()) {
        ch.def.sources.push_back({*kind, str(s, "id"), str(s, "label")});
      }
    }
  }
  if (const auto it = data.find("pool"); it != data.end() && it->is_array()) {
    for (const auto& p : *it) {
      if (!p.is_object()) {
        continue;
      }
      PoolItem item;
      item.id = str(p, "id");
      item.title = str(p, "title");
      item.episode_title = str(p, "episode");
      item.series_id = str(p, "series_id");
      item.season = num<int>(p, "season", -1);
      item.episode = num<int>(p, "number", -1);
      item.runtime = num<std::int64_t>(p, "runtime", 0);
      item.overview = str(p, "overview");
      item.art_id = str(p, "art");
      if (!item.id.empty() && item.runtime > 0) {
        ch.pool.push_back(std::move(item));
      }
    }
  }
  if (const auto it = data.find("cursor"); it != data.end() && it->is_object()) {
    ch.cursor.round = num<std::uint64_t>(*it, "round", 0);
    ch.cursor.index = num<std::int64_t>(*it, "index", -1);
    ch.cursor.last_item_id = str(*it, "last_item_id");
    ch.cursor.round_avoid = str(*it, "round_avoid");
    ch.cursor.since_break = std::max<std::int64_t>(0, num<std::int64_t>(*it, "since_break", 0));
  }
  if (const auto it = data.find("schedule"); it != data.end() && it->is_array()) {
    for (const auto& e : *it) {
      if (!e.is_object()) {
        continue;
      }
      ScheduleEntry entry;
      entry.start = num<std::int64_t>(e, "start", 0);
      entry.end = num<std::int64_t>(e, "end", 0);
      entry.filler = e.value("filler", false);
      entry.item_id = str(e, "item_id");
      entry.title = str(e, "title");
      entry.episode_title = str(e, "episode");
      entry.synopsis = str(e, "synopsis");
      if (entry.end <= entry.start || (!entry.filler && entry.item_id.empty())) {
        continue;
      }
      // Keep the timeline contiguous and sorted; drop anything out of order.
      if (!ch.schedule.empty() && entry.start != ch.schedule.back().end) {
        TV_LOG_WARN(log::kVirtual, "Schedule of '{}' has a gap at {}; truncating",
                    ch.def.name, entry.start);
        break;
      }
      ch.schedule.push_back(std::move(entry));
    }
  }
  return ch;
}

PoolItem pool_item(const JellyfinItem& item) {
  PoolItem p;
  p.id = item.id;
  p.runtime = item.runtime;
  p.overview = item.overview;
  if (item.type == "Episode") {
    p.title = item.series_name.empty() ? item.name : item.series_name;
    p.series_id = item.series_id.empty() ? item.id : item.series_id;
    p.season = item.season;
    p.episode = item.episode;
    std::string label;
    if (item.season >= 0 && item.episode >= 0) {
      label = "S" + std::to_string(item.season) + "E" + std::to_string(item.episode);
    }
    if (!item.name.empty()) {
      label += (label.empty() ? "" : " · ") + item.name;
    }
    p.episode_title = label;
  } else {
    p.title = item.display_title();
  }
  return p;
}

}  // namespace

const char* to_string(Provider provider) {
  return provider == Provider::Navidrome ? "navidrome" : "jellyfin";
}

VirtualChannelDef default_def(Provider provider) {
  VirtualChannelDef def;
  def.provider = provider;
  if (provider == Provider::Navidrome) {
    def.filler_seconds = kMusicFillerSeconds;
    def.break_every_seconds = kMusicBreakEvery;
  }
  return def;
}

std::int64_t schedule_horizon(const VirtualChannelDef& def) {
  return def.music() ? kMusicScheduleHorizon : kScheduleHorizon;
}

const char* to_string(SourceKind kind) {
  switch (kind) {
    case SourceKind::Genre:
      return "genre";
    case SourceKind::Series:
      return "series";
    case SourceKind::Movie:
      return "movie";
    case SourceKind::Collection:
      return "collection";
    case SourceKind::Artist:
      return "artist";
    case SourceKind::Album:
      return "album";
    case SourceKind::Playlist:
      return "playlist";
  }
  return "series";
}

const char* to_string(PlayOrder order) {
  return order == PlayOrder::Shuffle ? "shuffle" : "sequential";
}

// ---- files --------------------------------------------------------------------

fs::path virtual_channel_path(const std::string& vid, const fs::path& dir) {
  return (dir.empty() ? Paths::virtual_dir() : dir) / (vid + ".json");
}

std::optional<VirtualChannel> load_virtual_channel(const fs::path& path) {
  try {
    std::ifstream in(path);
    if (!in) {
      return std::nullopt;
    }
    json data;
    in >> data;
    if (!data.is_object()) {
      TV_LOG_WARN(log::kVirtual, "{} is not a JSON object; skipping it", path.string());
      return std::nullopt;
    }
    auto ch = from_json(data);
    if (ch.def.vid.empty()) {
      ch.def.vid = path.stem().string();
    }
    return ch;
  } catch (const std::exception& exc) {
    TV_LOG_ERROR(log::kVirtual, "Could not read virtual channel {}: {}", path.string(),
                 log::describe(exc));
    return std::nullopt;
  }
}

std::vector<VirtualChannel> load_virtual_channels(const fs::path& dir_arg) {
  const fs::path dir = dir_arg.empty() ? Paths::virtual_dir() : dir_arg;
  std::vector<VirtualChannel> out;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    if (entry.path().extension() != ".json") {
      continue;
    }
    if (auto ch = load_virtual_channel(entry.path())) {
      out.push_back(std::move(*ch));
    }
  }
  std::sort(out.begin(), out.end(), [](const VirtualChannel& a, const VirtualChannel& b) {
    return a.def.vid < b.def.vid;
  });
  return out;
}

void save_virtual_channel(const VirtualChannel& channel, const fs::path& dir) {
  write_file_atomic(virtual_channel_path(channel.def.vid, dir), to_json(channel).dump() + "\n",
                    false);
}

bool remove_virtual_channel(const std::string& vid, const fs::path& dir) {
  std::error_code ec;
  const bool removed = fs::remove(virtual_channel_path(vid, dir), ec);
  if (ec) {
    TV_LOG_WARN(log::kVirtual, "Could not delete virtual channel {}: {}", vid, ec.message());
  }
  return removed;
}

std::string new_virtual_id() {
  std::ostringstream oss;
  oss << std::hex << new_virtual_seed() << new_virtual_seed();
  return oss.str().substr(0, 16);
}

std::uint64_t new_virtual_seed() {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  return rng() | (1ull << 63);  // never 0, always 16 hex digits
}

// ---- pool -----------------------------------------------------------------------

std::vector<PoolItem> build_pool(const VirtualChannelDef& def, const JellyfinClient& client) {
  std::vector<PoolItem> pool;
  std::set<std::string> seen;
  auto add = [&](const JellyfinItem& item) {
    if (item.runtime <= 0 || (item.type != "Episode" && item.type != "Movie" &&
                              item.type != "Video" && item.type != "MusicVideo")) {
      return;
    }
    if (seen.insert(item.id).second) {
      pool.push_back(pool_item(item));
    }
  };
  auto expand = [&](const JellyfinItem& item) {
    if (item.type == "Series") {
      for (const auto& ep : client.episodes(item.id)) {
        add(ep);
      }
    } else {
      add(item);
    }
  };

  std::vector<std::string> movie_ids;
  for (const auto& s : def.sources) {
    if (s.kind == SourceKind::Movie) {
      movie_ids.push_back(s.id);
    }
  }
  std::map<std::string, JellyfinItem> movies;
  for (auto& item : client.items_by_id(movie_ids)) {
    movies.emplace(item.id, std::move(item));
  }

  for (const auto& source : def.sources) {
    switch (source.kind) {
      case SourceKind::Genre:  // movies only; shows are picked by name
        for (const auto& movie : client.movies(source.id)) {
          add(movie);
        }
        break;
      case SourceKind::Series:
        for (const auto& ep : client.episodes(source.id)) {
          add(ep);
        }
        break;
      case SourceKind::Movie:
        if (const auto it = movies.find(source.id); it != movies.end()) {
          add(it->second);
        } else {
          TV_LOG_WARN(log::kVirtual, "'{}' is no longer in the Jellyfin library", source.label);
        }
        break;
      case SourceKind::Collection:
        for (const auto& item : client.children(source.id)) {
          expand(item);
        }
        break;
      case SourceKind::Artist:
      case SourceKind::Album:
      case SourceKind::Playlist:
        break;  // music sources; not Jellyfin's
    }
  }
  TV_LOG_INFO(log::kVirtual, "Channel '{}': {} playable item(s) from {} source(s)", def.name,
              pool.size(), def.sources.size());
  return pool;
}

std::vector<const PoolItem*> play_order(const VirtualChannelDef& def,
                                        const std::vector<PoolItem>& pool, std::uint64_t round,
                                        const std::string& avoid_first) {
  std::vector<const PoolItem*> order;
  order.reserve(pool.size());
  if (def.order == PlayOrder::Shuffle) {
    for (const auto& item : pool) {
      order.push_back(&item);
    }
    SplitMix rng{def.seed ^ (round * 0xD1B54A32D192ED03ull)};
    for (std::size_t i = order.size(); i > 1; --i) {
      std::swap(order[i - 1], order[rng.below(i)]);
    }
    if (order.size() > 1 && !avoid_first.empty() && order.front()->id == avoid_first) {
      std::swap(order[0], order[1 + rng.below(order.size() - 1)]);
    }
    return order;
  }
  if (def.music()) {
    // Sequential music: the order the songs were gathered in.
    for (const auto& item : pool) {
      order.push_back(&item);
    }
    return order;
  }

  // Sequential: one queue per series (first-seen order), movies form one more.
  std::vector<std::vector<const PoolItem*>> queues;
  std::map<std::string, std::size_t> queue_of;
  std::vector<const PoolItem*> movies;
  for (const auto& item : pool) {
    if (item.series_id.empty()) {
      movies.push_back(&item);
      continue;
    }
    auto [it, inserted] = queue_of.emplace(item.series_id, queues.size());
    if (inserted) {
      queues.emplace_back();
    }
    queues[it->second].push_back(&item);
  }
  for (auto& q : queues) {
    std::stable_sort(q.begin(), q.end(), [](const PoolItem* a, const PoolItem* b) {
      return std::tie(a->season, a->episode) < std::tie(b->season, b->episode);
    });
  }
  if (!movies.empty()) {
    std::stable_sort(movies.begin(), movies.end(),
                     [](const PoolItem* a, const PoolItem* b) { return a->title < b->title; });
    queues.push_back(std::move(movies));
  }
  for (std::size_t i = 0;; ++i) {
    bool any = false;
    for (const auto& q : queues) {
      if (i < q.size()) {
        order.push_back(q[i]);
        any = true;
      }
    }
    if (!any) {
      break;
    }
  }
  return order;
}

// ---- schedule ---------------------------------------------------------------------

void extend_schedule(VirtualChannel& ch, std::int64_t until, std::int64_t start) {
  if (ch.pool.empty()) {
    return;
  }
  std::int64_t t = ch.schedule.empty() ? start - (((start % kScheduleAlign) + kScheduleAlign) %
                                                  kScheduleAlign)
                                       : ch.schedule.back().end;
  auto& cur = ch.cursor;
  auto order = play_order(ch.def, ch.pool, cur.round, cur.round_avoid);

  // Where to continue: after the last item that aired, found by id.
  std::size_t next = 0;
  if (cur.index >= 0) {
    const auto idx = static_cast<std::size_t>(cur.index);
    if (idx < order.size() && order[idx]->id == cur.last_item_id) {
      next = idx + 1;
    } else {
      const auto it = std::find_if(order.begin(), order.end(), [&](const PoolItem* p) {
        return p->id == cur.last_item_id;
      });
      // A removed item: whatever slid into its place airs next.
      next = it != order.end() ? static_cast<std::size_t>(it - order.begin()) + 1
                               : std::min(idx, order.size());
    }
  }

  while (t < until) {
    if (next >= order.size()) {
      ++cur.round;
      cur.round_avoid = cur.last_item_id;
      order = play_order(ch.def, ch.pool, cur.round, cur.round_avoid);
      next = 0;
    }
    const PoolItem& item = *order[next];
    ScheduleEntry entry;
    entry.start = t;
    entry.end = t + item.runtime;
    entry.item_id = item.id;
    entry.title = item.title;
    entry.episode_title = item.episode_title;
    ch.schedule.push_back(std::move(entry));
    t += item.runtime;
    cur.index = static_cast<std::int64_t>(next);
    cur.last_item_id = item.id;
    ++next;
    cur.since_break += item.runtime;
    const bool break_due =
        ch.def.break_every_seconds <= 0 || cur.since_break >= ch.def.break_every_seconds;
    if (ch.def.filler_seconds > 0 && break_due) {
      ScheduleEntry filler;
      filler.start = t;
      filler.end = t + ch.def.filler_seconds;
      filler.filler = true;
      ch.schedule.push_back(std::move(filler));
      t += ch.def.filler_seconds;
    }
    if (break_due) {
      cur.since_break = 0;
    }
  }
}

void prune_schedule(VirtualChannel& ch, std::int64_t now) {
  const auto keep_from = now - kScheduleKeepPast;
  if (!ch.schedule.empty() && ch.schedule.front().end < keep_from - kSchedulePruneBatch) {
    // Entries are in time order with ascending ends: binary search.
    const auto first_kept =
        std::lower_bound(ch.schedule.begin(), ch.schedule.end(), keep_from,
                         [](const ScheduleEntry& e, std::int64_t t) { return e.end < t; });
    ch.schedule.erase(ch.schedule.begin(), first_kept);
  }
}

bool schedule_due(const VirtualChannel& ch, std::int64_t now) {
  return !ch.pool.empty() &&
         (ch.schedule.empty() ||
          ch.schedule.back().end < now + schedule_horizon(ch.def) - kScheduleRefillMargin);
}

bool update_schedule(VirtualChannel& ch, std::int64_t now) {
  prune_schedule(ch, now);
  bool extended = false;
  const auto horizon = schedule_horizon(ch.def);
  if (ch.schedule.empty() || ch.schedule.back().end < now + horizon - kScheduleRefillMargin) {
    const auto before = ch.schedule.size();
    extend_schedule(ch, now + horizon, now);
    extended = ch.schedule.size() != before;
  }
  return extended;
}

PlanSnapshot plan_snapshot(const VirtualChannel& ch, std::optional<std::int64_t> replan_from) {
  PlanSnapshot snap;
  snap.channel.def = ch.def;
  snap.channel.pool = ch.pool;
  snap.channel.pool_updated = ch.pool_updated;
  snap.channel.cursor = ch.cursor;
  const auto& sched = ch.schedule;
  std::size_t begin = sched.size();
  std::size_t end = sched.size();
  if (!replan_from) {
    if (!sched.empty()) {
      begin = sched.size() - 1;  // extend_schedule continues from the last end
    }
  } else {
    // What truncate_schedule(*replan_from) keeps: entries that started by
    // then, plus the break after the current item.
    end = 0;
    while (end < sched.size() && sched[end].start <= *replan_from) {
      ++end;
    }
    if (end > 0 && end < sched.size() && !sched[end - 1].filler && sched[end].filler) {
      ++end;
    }
    // Back to the last break before the newest item: enough for truncate to
    // find that item and count the music aired since the break.
    begin = end;
    bool seen_item = false;
    while (begin > 0) {
      --begin;
      if (!sched[begin].filler) {
        seen_item = true;
      } else if (seen_item) {
        break;
      }
    }
  }
  if (begin >= sched.size()) {
    snap.replace_all = true;
    return snap;
  }
  snap.from = sched[begin].start;
  snap.channel.schedule.assign(sched.begin() + static_cast<std::ptrdiff_t>(begin),
                               sched.begin() + static_cast<std::ptrdiff_t>(end));
  return snap;
}

void apply_plan(VirtualChannel& ch, PlanSnapshot plan) {
  if (plan.replace_all) {
    ch.schedule = std::move(plan.channel.schedule);
  } else {
    const auto first_replaced =
        std::lower_bound(ch.schedule.begin(), ch.schedule.end(), plan.from,
                         [](const ScheduleEntry& e, std::int64_t t) { return e.start < t; });
    ch.schedule.erase(first_replaced, ch.schedule.end());
    ch.schedule.insert(ch.schedule.end(), std::make_move_iterator(plan.channel.schedule.begin()),
                       std::make_move_iterator(plan.channel.schedule.end()));
  }
  ch.cursor = std::move(plan.channel.cursor);
}

void truncate_schedule(VirtualChannel& ch, std::int64_t now) {
  auto& sched = ch.schedule;
  // Keep entries that started by `now`, plus the break after the current item.
  std::size_t keep = 0;
  while (keep < sched.size() && sched[keep].start <= now) {
    ++keep;
  }
  if (keep > 0 && keep < sched.size() && !sched[keep - 1].filler && sched[keep].filler) {
    ++keep;
  }
  sched.erase(sched.begin() + static_cast<std::ptrdiff_t>(keep), sched.end());
  std::string last;
  for (auto it = sched.rbegin(); it != sched.rend(); ++it) {
    if (!it->filler) {
      last = it->item_id;
      break;
    }
  }
  // Music aired since the last break that was kept.
  ch.cursor.since_break = 0;
  for (auto it = sched.rbegin(); it != sched.rend() && !it->filler; ++it) {
    ch.cursor.since_break += it->end - it->start;
  }
  if (last.empty()) {
    ch.cursor = ScheduleCursor{ch.cursor.round, -1, {}, ch.cursor.round_avoid, 0};
  } else {
    // Found by id in the current round's order; index 0 is only a hint.
    ch.cursor.last_item_id = last;
    ch.cursor.index = 0;
  }
}

int entry_at(const std::vector<ScheduleEntry>& schedule, std::int64_t now) {
  const auto it = std::upper_bound(schedule.begin(), schedule.end(), now,
                                   [](std::int64_t t, const ScheduleEntry& e) { return t < e.start; });
  if (it == schedule.begin()) {
    return -1;
  }
  const auto& entry = *(it - 1);
  return now < entry.end ? static_cast<int>(it - 1 - schedule.begin()) : -1;
}

const ScheduleEntry* next_item(const std::vector<ScheduleEntry>& schedule, int i) {
  for (std::size_t j = static_cast<std::size_t>(std::max(i + 1, 0)); j < schedule.size(); ++j) {
    if (!schedule[j].filler) {
      return &schedule[j];
    }
  }
  return nullptr;
}

GuideProgram to_program(const ScheduleEntry& entry) {
  GuideProgram p;
  p.start = entry.start;
  p.end = entry.end;
  if (entry.filler) {
    p.title = "Coming up next";
    p.filler = true;
  } else {
    p.title = entry.title;
    p.episode_title = entry.episode_title;
    p.synopsis = entry.synopsis;
  }
  return p;
}

NowNext virtual_now_next(const std::vector<ScheduleEntry>& schedule, std::int64_t now) {
  NowNext info;
  const int i = entry_at(schedule, now);
  if (i >= 0 && !schedule[static_cast<std::size_t>(i)].filler) {
    info.now = to_program(schedule[static_cast<std::size_t>(i)]);
  }
  int from = i;
  if (i < 0) {
    // Before the schedule starts: the first item is next.
    from = -1;
    if (!schedule.empty() && schedule.front().start <= now) {
      return info;  // after it ends: nothing known
    }
  }
  if (const auto* next = next_item(schedule, from)) {
    info.next = to_program(*next);
  }
  return info;
}

namespace {

/** First entry still running at `from` (entries are in time order). */
std::vector<ScheduleEntry>::const_iterator first_overlapping(
    const std::vector<ScheduleEntry>& schedule, std::int64_t from) {
  return std::upper_bound(schedule.begin(), schedule.end(), from,
                          [](std::int64_t t, const ScheduleEntry& e) { return t < e.end; });
}

}  // namespace

std::vector<GuideProgram> virtual_programs(const std::vector<ScheduleEntry>& schedule,
                                           std::int64_t from, std::int64_t to) {
  std::vector<GuideProgram> out;
  for (auto it = first_overlapping(schedule, from); it != schedule.end() && it->start < to;
       ++it) {
    out.push_back(to_program(*it));
  }
  return out;
}

namespace {

void fill_synopsis(const VirtualChannel& ch, GuideProgram& p, const std::string& item_id) {
  if (!p.synopsis.empty() || item_id.empty()) {
    return;
  }
  for (const auto& item : ch.pool) {
    if (item.id == item_id) {
      p.synopsis = item.overview;
      return;
    }
  }
}

}  // namespace

NowNext virtual_now_next(const VirtualChannel& ch, std::int64_t now) {
  NowNext info = virtual_now_next(ch.schedule, now);
  const int i = entry_at(ch.schedule, now);
  if (info.now && i >= 0) {
    fill_synopsis(ch, *info.now, ch.schedule[static_cast<std::size_t>(i)].item_id);
  }
  if (info.next) {
    const ScheduleEntry* next = next_item(ch.schedule, i >= 0 ? i : -1);
    if (next && next->start == info.next->start) {
      fill_synopsis(ch, *info.next, next->item_id);
    }
  }
  return info;
}

std::vector<GuideProgram> virtual_programs(const VirtualChannel& ch, std::int64_t from,
                                           std::int64_t to) {
  std::vector<GuideProgram> out;
  for (auto it = first_overlapping(ch.schedule, from);
       it != ch.schedule.end() && it->start < to; ++it) {
    out.push_back(to_program(*it));
    fill_synopsis(ch, out.back(), it->item_id);
  }
  return out;
}

}  // namespace tv
