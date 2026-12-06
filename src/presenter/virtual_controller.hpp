#pragma once

#include "infra/background.hpp"
#include "infra/play_options.hpp"
#include "model/channel.hpp"
#include "model/jellyfin.hpp"
#include "model/virtual_channel.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <sigc++/connection.h>

namespace tv {

/**
 * Runs the virtual (Jellyfin) channels: keeps their schedules topped up and
 * saved, refreshes each channel's item pool from Jellyfin about once a day,
 * shows now/next in the channel list, and is the tuner for whichever virtual
 * channel is playing.
 *
 * Tuning follows the schedule like a broadcast: the item airing now starts
 * at the offset the clock says, breaks show a "Coming up next" card, and the
 * next entry starts when the current one's time is up (a file that ends
 * early leaves the card up until then). Playback is checked against the
 * schedule every tick and after loading, and nudged back when it drifts
 * (buffering, suspend, clock changes). Nothing can be paused or skipped.
 *
 * UI thread only; Jellyfin requests and file writes run in the background.
 */
class VirtualController {
 public:
  enum class ItemStatus { Ok, Missing, Unauthorized, Unreachable, Error };

  struct Deps {
    /** Channel row: one-line summary and tooltip ("" clears). */
    std::function<void(const std::string& channel_id, const std::string& line,
                       const std::string& tooltip)>
        show_channel;
    /** Playback bar details while a virtual channel is tuned. */
    std::function<void(const std::string& details)> show_playing;

    /** Player: start media; returns its generation (see MediaEvent). */
    std::function<int(const std::string& url, const PlayOptions& options)> play;
    /** Player: show a text card (same generation while a card stays up). */
    std::function<int(const std::string& ass_text)> show_card;
    std::function<void(double seconds)> seek;
    /** Player: current position; `done` may run on any thread. */
    std::function<void(std::function<void(std::optional<double>)> done)> query_position;

    /** Resolves a channel's items through Jellyfin. Worker thread; may throw. */
    std::function<std::vector<PoolItem>(const VirtualChannelDef&, const JellyfinAuth&)>
        fetch_pool;
    /** Why an item failed to play. Worker thread. */
    std::function<ItemStatus(const std::string& item_id, const JellyfinAuth&)> check_item;

    /** Channel files; empty disables saving (tests). */
    std::filesystem::path dir;
    /** Unix seconds; injectable for tests. */
    std::function<std::int64_t()> clock;
    std::chrono::milliseconds tick{std::chrono::seconds(30)};
    /** Seconds playback may drift from the schedule before it is corrected. */
    double max_drift = 5.0;
    /** Seconds between failed pool refreshes. */
    std::int64_t retry_seconds = 15 * 60;
  };

  /** Production wiring: Jellyfin, Paths::virtual_dir() and the system clock. */
  static Deps default_deps();

  /**
   * Loads every channel file from deps.dir in the background (a year-long
   * schedule is megabytes of JSON); until then rows read "Loading…" and a
   * tune waits for it.
   */
  explicit VirtualController(Deps deps);
  ~VirtualController();

  VirtualController(const VirtualController&) = delete;
  VirtualController& operator=(const VirtualController&) = delete;

  /** After sign-in or sign-out. Retunes if needed and refreshes stale pools. */
  void set_auth(JellyfinAuth auth);
  const JellyfinAuth& auth() const { return auth_; }

  /** Call after every channel list rebuild (virtual rows are picked out). */
  void set_channels(const std::vector<Channel>& channels);

  /** A new channel from the wizard (pool already fetched): schedule and save. */
  void create(VirtualChannelDef def, std::vector<PoolItem> pool);
  /**
   * New definition from the wizard's Edit: the pool is replaced and
   * everything after the item airing now is planned afresh.
   */
  void update(VirtualChannelDef def, std::vector<PoolItem> pool);
  /** Re-reads the library and replans everything after what is airing now. */
  void rebuild(const std::string& vid);
  /** Deletes the channel's file and forgets it. */
  void forget(const std::string& vid);
  const VirtualChannel* find(const std::string& vid) const;
  /** True once the channel files have been read. */
  bool ready() const { return loaded_; }

  void tune(const Channel& channel);
  void untune();
  bool tuned() const { return tuned_.has_value(); }
  /** From the player, on the UI thread. */
  void on_media_event(const MediaEvent& event);

  /** Guide-grid listings for [from, to) (breaks included). */
  std::vector<GuideProgram> programs(const std::string& vid, std::int64_t from,
                                     std::int64_t to) const;

 private:
  enum class Showing { Nothing, Item, Card };

  void on_loaded(std::vector<VirtualChannel> loaded);
  void on_tick();
  void housekeeping(std::int64_t now);
  void refresh_pool(const std::string& vid, bool rebuild_after);
  void on_pool(const std::string& vid, std::optional<std::vector<PoolItem>> pool,
               bool unauthorized);
  void save(const std::string& vid);
  void apply();

  void play_now();
  void show_card(const std::string& headline, const std::string& detail, bool countdown);
  void update_card();
  std::string card_text() const;
  void schedule_boundary(std::int64_t at);
  void check_drift(double tolerance);
  void diagnose_failure(const std::string& item_id);
  VirtualChannel* tuned_channel();

  Deps deps_;
  JellyfinAuth auth_;
  std::map<std::string, VirtualChannel> channels_;  // by vid
  std::map<std::string, std::string> rows_;         // vid -> channel list id
  std::set<std::string> refreshing_;                // pool fetches in flight
  std::set<std::string> rebuild_pending_;
  std::map<std::string, std::int64_t> last_attempt_;  // pool fetch, by vid
  bool loaded_ = false;                // channel files read
  std::set<std::string> forgotten_;    // removed before the files were read

  // Tuner
  std::optional<Channel> tuned_;
  std::string tuned_vid_;
  Showing showing_ = Showing::Nothing;
  int gen_ = 0;
  std::int64_t entry_start_ = 0;  // the entry (item or break) on screen
  std::int64_t entry_end_ = 0;
  std::string item_id_;
  std::string card_headline_;
  std::string card_detail_;
  bool countdown_ = false;

  bg::LifetimePtr life_ = bg::Lifetime::create();
  sigc::connection tick_;
  sigc::connection boundary_;
  sigc::connection card_timer_;
};

}  // namespace tv
