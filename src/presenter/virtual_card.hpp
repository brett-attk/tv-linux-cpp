#pragma once

#include <cstdint>
#include <optional>
#include <string>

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

/** "4:05"; negative counts as zero. */
std::string format_countdown(std::int64_t seconds);

}  // namespace tv
