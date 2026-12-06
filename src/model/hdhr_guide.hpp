#pragma once

// TV listings for HDHomeRun channels from SiliconDust's online guide
// (api.hdhomerun.com). The tuner itself has no guide data; the request is
// authorised with the DeviceAuth code from the tuner's discover.json.

#include "model/hdhomerun.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace tv {

constexpr const char* kHdhrGuideUrl = "https://api.hdhomerun.com/api/guide.php";

struct GuideProgram {
  std::int64_t start = 0;  // Unix seconds
  std::int64_t end = 0;
  std::string title;
  std::string episode_title;
  std::string synopsis;
  /** A virtual channel's break between items (drawn differently in the guide). */
  bool filler = false;
};

/** Programs per guide number ("2.1"), each list sorted by start time. */
using GuideByNumber = std::map<std::string, std::vector<GuideProgram>>;

/** Where a saved HDHomeRun stream URL points. */
struct HdhrStreamRef {
  std::string device_base;   // "http://192.168.1.27" (the device's web port)
  std::string guide_number;  // "2.1"
};

/**
 * Recognises HDHomeRun stream URLs: http://HOST[:PORT]/auto/vNUM or
 * /tunerN/vNUM, optionally with a query. Anything else gives nullopt.
 */
std::optional<HdhrStreamRef> parse_stream_url(const std::string& url);

/** Parses guide.php output; malformed channels and programs are skipped. */
GuideByNumber parse_guide(const nlohmann::json& payload);

/**
 * Reads DeviceAuth from <device_base>/discover.json, then downloads the guide.
 * Throws HdhrError on failure. Blocking.
 */
GuideByNumber fetch_guide(const std::string& device_base,
                          double timeout = kHdhrDefaultTimeout,
                          const JsonGetter& getter = {});

/** Guides per device base URL ("http://192.168.1.27"). */
using GuideByDevice = std::map<std::string, GuideByNumber>;

/** Refetch this long before saved listings run out, so "next" stays known. */
constexpr std::int64_t kGuideRefreshMargin = 30 * 60;

/**
 * When the saved listings stop covering every channel: the earliest of the
 * channels' last end times. 0 for an empty guide.
 */
std::int64_t coverage_end(const GuideByNumber& guide);

/**
 * True if `now` falls inside the saved listings for every channel (with
 * kGuideRefreshMargin to spare), i.e. no download is needed.
 */
bool guide_is_current(const GuideByNumber& guide, std::int64_t now);

/** Drops programs that ended before `now`, and channels left empty. */
void prune_guide(GuideByNumber& guide, std::int64_t now);

/**
 * The on-disk cache: titles, times, episode titles and synopses only (never
 * DeviceAuth). Loading tolerates a missing or damaged file (returns empty);
 * saving writes atomically with owner-only permissions and throws on error.
 */
GuideByDevice load_guide_cache(const std::filesystem::path& path);
void save_guide_cache(const std::filesystem::path& path, const GuideByDevice& guides);

struct NowNext {
  std::optional<GuideProgram> now;
  std::optional<GuideProgram> next;
  bool empty() const { return !now && !next; }
};

NowNext now_next(const std::vector<GuideProgram>& programs, std::int64_t now);

/** One line for the channel list: "Title · until 8:00 PM" / "Next: Title at 9:00 PM". */
std::string format_now_line(const NowNext& info);

/** Multi-line tooltip: times, episode, synopsis, and what's next. */
std::string format_guide_tooltip(const NowNext& info);

/** Local clock time, e.g. "8:00 PM". */
std::string format_clock(std::int64_t unix_seconds);

}  // namespace tv
