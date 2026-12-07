#pragma once

// Virtual channels: a timed schedule of Jellyfin items (video) or Navidrome
// songs (music), like a TV or radio station.
// Each channel is one JSON file holding what to air (the definition), the
// items it may air (the pool, refreshed from Jellyfin now and then) and the
// schedule itself: absolute start/end times, so whoever tunes in joins the
// item that is "on" right now, at the right offset. Every item is followed by
// a short break that shows what's coming up next (video), or songs play
// back-to-back with a station break every so often (music).
//
// Scheduling is deterministic: the same definition, pool and cursor always
// produce the same schedule (the shuffle does not use std::shuffle, whose
// output differs between standard libraries).

#include "model/hdhr_guide.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace tv {

class JellyfinClient;

/** Plan a year of video programming ahead (see schedule_horizon())... */
constexpr std::int64_t kScheduleHorizon = 365 * 24 * 3600;
/** ...or three months of music (songs are short: ~33k entries)... */
constexpr std::int64_t kMusicScheduleHorizon = 90 * 24 * 3600;
/** ...topping it up daily, so the full horizon is always planned... */
constexpr std::int64_t kScheduleRefillMargin = 24 * 3600;
constexpr std::int64_t kScheduleRefill = kScheduleHorizon - kScheduleRefillMargin;
/** ...and dropping entries that ended longer ago than this. */
constexpr std::int64_t kScheduleKeepPast = 24 * 3600;
/** ...in batches: only once this much more has aged out (keeps erases rare). */
constexpr std::int64_t kSchedulePruneBatch = 6 * 3600;
/**
 * When the library changes, the coming week stays as planned (like a printed
 * TV guide) and everything after it is replanned with the new items.
 */
constexpr std::int64_t kSchedulePinned = 7 * 24 * 3600;
/** Re-read the library for new or removed items at most this often. */
constexpr std::int64_t kPoolRefreshInterval = 24 * 3600;
constexpr std::int64_t kDefaultFillerSeconds = 5 * 60;
/** Music: a station break of this length... */
constexpr std::int64_t kMusicFillerSeconds = 2 * 60;
/** ...once this much music has played. */
constexpr std::int64_t kMusicBreakEvery = 30 * 60;
/** New schedules start on the most recent :00 or :30. */
constexpr std::int64_t kScheduleAlign = 30 * 60;

/** Where a channel's items come from. */
enum class Provider { Jellyfin, Navidrome };
/** Genre: movie genres (Jellyfin) or song genres (Navidrome). */
enum class SourceKind { Genre, Series, Movie, Collection, Artist, Album, Playlist };
enum class PlayOrder { Sequential, Shuffle };

const char* to_string(Provider provider);
const char* to_string(SourceKind kind);
const char* to_string(PlayOrder order);

struct VirtualSource {
  SourceKind kind = SourceKind::Series;
  std::string id;     // server item id; the genre name for SourceKind::Genre
  std::string label;  // shown in the wizard
  bool operator==(const VirtualSource& o) const {
    return kind == o.kind && id == o.id && label == o.label;
  }
};

/** What the user chose in the wizard. */
struct VirtualChannelDef {
  std::string vid;
  std::string name;
  std::vector<VirtualSource> sources;
  PlayOrder order = PlayOrder::Sequential;
  std::uint64_t seed = 0;
  Provider provider = Provider::Jellyfin;
  /** Length of each break (0: none). */
  std::int64_t filler_seconds = kDefaultFillerSeconds;
  /** A break once this much has aired; 0 means after every item (video). */
  std::int64_t break_every_seconds = 0;
  std::int64_t created = 0;

  bool music() const { return provider == Provider::Navidrome; }
};

/** A new definition with the provider's defaults (breaks, lengths). */
VirtualChannelDef default_def(Provider provider);

/** How far ahead to plan: a year for video, three months for music. */
std::int64_t schedule_horizon(const VirtualChannelDef& def);

/**
 * One playable item. Music: title = song, episode_title = "Artist · Album",
 * series_id = album id, season = disc, episode = track, art_id = cover.
 */
struct PoolItem {
  std::string id;
  std::string title;          // series name, or the movie's title (with year)
  std::string episode_title;  // "S4E11 · The Contest"; empty for movies
  std::string series_id;      // empty for movies
  int season = -1;
  int episode = -1;
  std::int64_t runtime = 0;  // seconds, > 0
  std::string overview;
  std::string art_id;  // cover art id (music)
};

struct ScheduleEntry {
  std::int64_t start = 0;  // Unix seconds
  std::int64_t end = 0;
  bool filler = false;     // the "Coming up next" break
  std::string item_id;     // empty for filler
  std::string title;
  std::string episode_title;
  /**
   * Not saved: a year of entries would repeat every synopsis many times. The
   * pool-aware lookups below fill it from the item (files from older builds
   * may still carry it).
   */
  std::string synopsis;
};

/** Where the schedule left off: position in the current pass over the pool. */
struct ScheduleCursor {
  std::uint64_t round = 0;
  std::int64_t index = -1;  // position of last_item_id in round `round`
  std::string last_item_id;
  /** The item that ended the previous round (keeps play_order reproducible). */
  std::string round_avoid;
  /** Seconds aired since the last break (for break_every_seconds). */
  std::int64_t since_break = 0;
};

struct VirtualChannel {
  VirtualChannelDef def;
  std::vector<PoolItem> pool;
  std::int64_t pool_updated = 0;
  ScheduleCursor cursor;
  std::vector<ScheduleEntry> schedule;  // sorted, contiguous
};

// ---- files ------------------------------------------------------------------

std::filesystem::path virtual_channel_path(const std::string& vid,
                                           const std::filesystem::path& dir = {});
/** nullopt if missing or unreadable (logged). */
std::optional<VirtualChannel> load_virtual_channel(const std::filesystem::path& path);
/** Every readable *.json in `dir` (default Paths::virtual_dir()), by vid. */
std::vector<VirtualChannel> load_virtual_channels(const std::filesystem::path& dir = {});
/** Atomic. Throws std::system_error / filesystem_error. */
void save_virtual_channel(const VirtualChannel& channel, const std::filesystem::path& dir = {});
/** Deletes the channel's file; true if it existed. Never throws. */
bool remove_virtual_channel(const std::string& vid, const std::filesystem::path& dir = {});

std::string new_virtual_id();
std::uint64_t new_virtual_seed();

// ---- pool ---------------------------------------------------------------------

/**
 * Resolves the sources into playable items through Jellyfin: genres and
 * collections expand to their series' episodes and movies; items without a
 * runtime are dropped and duplicates removed. Blocking; throws JellyfinError.
 */
std::vector<PoolItem> build_pool(const VirtualChannelDef& def, const JellyfinClient& client);

/**
 * The order of one pass over the pool. Sequential video: series interleaved
 * round-robin (each in season/episode order), with all movies forming one
 * more series in title order. Sequential music: pool order (playlist order,
 * albums in track order). Shuffle: a permutation seeded by def.seed and
 * `round` that never starts with `avoid_first` (the item that just aired).
 */
std::vector<const PoolItem*> play_order(const VirtualChannelDef& def,
                                        const std::vector<PoolItem>& pool,
                                        std::uint64_t round,
                                        const std::string& avoid_first = {});

// ---- schedule -------------------------------------------------------------------

/**
 * Appends items until the schedule reaches `until`, with a filler break after
 * every item (break_every_seconds == 0) or once break_every_seconds of items
 * have aired. An empty schedule starts at `start` (rounded down to kScheduleAlign).
 * Continues from the cursor by item id, so library changes do not reshuffle
 * what already aired. No-op with an empty pool.
 */
void extend_schedule(VirtualChannel& channel, std::int64_t until, std::int64_t start);

/**
 * Housekeeping for `now`: tops the schedule up to now + schedule_horizon()
 * once less than a day short of it (about daily), and drops entries that
 * ended over kScheduleKeepPast ago, in kSchedulePruneBatch batches. If the
 * whole schedule is that old (the app was not run for a while), the timeline
 * restarts at `now`, continuing the play order where it left off.
 *
 * Returns true when the schedule was extended: the change worth saving.
 * Pruning alone returns false; old entries in the file are harmless, and the
 * next top-up saves the trimmed schedule. (Saving on every prune rewrote a
 * multi-megabyte file every half hour per channel.)
 */
bool update_schedule(VirtualChannel& channel, std::int64_t now);

/** Drops entries that ended over kScheduleKeepPast ago (cheap; part of update_schedule). */
void prune_schedule(VirtualChannel& channel, std::int64_t now);

/** True when update_schedule() would extend the schedule at `now`. */
bool schedule_due(const VirtualChannel& channel, std::int64_t now);

/**
 * Planning off the UI thread. A snapshot holds what extend/truncate need --
 * the definition, pool and cursor, and only the schedule entries the plan
 * builds on -- so taking one never copies a year of entries. A worker plans
 * on `channel`; apply_plan() then replaces every entry starting at `from` or
 * later with the snapshot's schedule.
 */
struct PlanSnapshot {
  VirtualChannel channel;
  std::int64_t from = 0;
  bool replace_all = false;  // the schedule was empty: `channel` is all of it
};

/**
 * A snapshot for topping the schedule up (`replan_from` empty: builds on the
 * last entry) or for truncate_schedule(channel, *replan_from) and planning
 * again from there (holds the entries that call keeps, back to the last
 * break before them). Prune first, so the snapshot never starts in the past.
 */
PlanSnapshot plan_snapshot(const VirtualChannel& channel,
                           std::optional<std::int64_t> replan_from);

/** Puts a finished plan into `channel` (schedule from `plan.from` on, and cursor). */
void apply_plan(VirtualChannel& channel, PlanSnapshot plan);

/**
 * Drops everything scheduled after what is airing at `now` (the current item
 * and its break are kept so nobody watching is cut off) and rewinds the
 * cursor to match, so the next extend_schedule() plans afresh from there
 * (e.g. after the definition or the pool changed).
 */
void truncate_schedule(VirtualChannel& channel, std::int64_t now);

/** Index of the entry airing at `now`, or -1. */
int entry_at(const std::vector<ScheduleEntry>& schedule, std::int64_t now);

/** First non-filler entry after index `i`; nullptr if none. */
const ScheduleEntry* next_item(const std::vector<ScheduleEntry>& schedule, int i);

/** Guide view of an entry (fillers become "Coming up next"). */
GuideProgram to_program(const ScheduleEntry& entry);

/**
 * Now/next for the channel list: during a break `now` is empty and `next`
 * is the upcoming item, so the row reads "Next: Title at 8:35 PM".
 */
NowNext virtual_now_next(const std::vector<ScheduleEntry>& schedule, std::int64_t now);

/** Entries overlapping [from, to) as guide programs (breaks included). */
std::vector<GuideProgram> virtual_programs(const std::vector<ScheduleEntry>& schedule,
                                           std::int64_t from, std::int64_t to);

/** As above, with synopses filled in from the channel's pool. */
NowNext virtual_now_next(const VirtualChannel& channel, std::int64_t now);
std::vector<GuideProgram> virtual_programs(const VirtualChannel& channel, std::int64_t from,
                                           std::int64_t to);

}  // namespace tv
