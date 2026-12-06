#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace tv {

/**
 * What a virtual channel's text card says: "Coming up next" during breaks,
 * or a status such as "Off the air". Plain data, so the layout below can be
 * tested on its own.
 */
struct CardInfo {
  std::string headline;  // shown in capitals, e.g. "Coming up next"
  std::string detail;    // used when there is no `next` program
  struct Next {
    std::string title;
    std::string episode_title;
    std::int64_t start = 0;  // Unix seconds
  };
  std::optional<Next> next;
  std::string channel_name;              // footer, left
  std::optional<std::int64_t> remaining;  // footer, right: seconds left (countdown)
};

/**
 * The card as mpv OSD (ASS) events in a 1280x720 space: a rounded, dark,
 * see-through panel (drawn over the no-signal snow) holding the text, with
 * the channel name and countdown in its footer. Text is escaped so it cannot
 * inject ASS tags; long titles are shrunk to fit.
 */
std::string render_card(const CardInfo& card);

/** What a music channel shows beside the album cover while a song plays. */
struct TrackCard {
  std::string title;
  std::string subtitle;  // "Artist · Album"
  std::int64_t elapsed = 0;   // seconds into the song
  std::int64_t duration = 0;  // seconds
  struct Upcoming {
    std::string title;
    std::string subtitle;
  };
  std::vector<Upcoming> up_next;  // at most the first 3 are shown
  std::string channel_name;
};

/**
 * The track card as mpv OSD (ASS) events in a 1280x720 space: a dark,
 * see-through panel on the right (the cover sits on the left) with the song,
 * a progress bar with times, and what plays next. Escaped like render_card.
 */
std::string render_track_card(const TrackCard& card);

/** At most `max_chars` characters (UTF-8 aware), ending in "…" if cut. */
std::string ellipsize(const std::string& text, std::size_t max_chars);

/** "4:05"; negative counts as zero. */
std::string format_countdown(std::int64_t seconds);

}  // namespace tv
