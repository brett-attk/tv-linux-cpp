#include "presenter/virtual_card.hpp"

#include "model/hdhr_guide.hpp"  // format_clock

#include <algorithm>
#include <cctype>

namespace tv {
namespace {

// Layout, in the 1280x720 overlay space.
constexpr int kPanelLeft = 190, kPanelRight = 1090, kPanelTop = 190, kPanelBottom = 490;
constexpr int kPanelRadius = 18;
constexpr int kTextCenterY = 322;
constexpr int kFooterInset = 30;
constexpr int kFooterLift = 22;
constexpr int kTitleSize = 56, kMinTitleSize = 30;
constexpr std::size_t kTitleFits = 26;  // characters that fit at full size

/** Text that is safe inside an ASS event: no tags, escapes or line breaks. */
std::string esc(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    switch (c) {
      case '{':
        out.push_back('(');
        break;
      case '}':
        out.push_back(')');
        break;
      case '\\':
        out.push_back('/');
        break;
      case '\n':
      case '\r':
        out.push_back(' ');
        break;
      default:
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

std::string n(int v) { return std::to_string(v); }

// Track card panel: right of the cover (see kCoverMarginRight in mpv_player.cpp).
constexpr int kTrackLeft = 690, kTrackRight = 1230, kTrackTop = 110, kTrackBottom = 610;
constexpr int kTrackInset = 32;
constexpr int kBarTop = kTrackTop + 200, kBarHeight = 8;
constexpr int kTrackTitleSize = 48, kTrackTitleFits = 18;  // characters at full size
constexpr std::size_t kUpNextShown = 3;

/** ASS drawing of a rectangle with rounded corners. */
std::string rounded_rect(int l, int t, int r, int b, int k) {
  auto corner = [](int cx, int cy, int ex, int ey) {
    return " b " + n(cx) + " " + n(cy) + " " + n(cx) + " " + n(cy) + " " + n(ex) + " " + n(ey);
  };
  return "m " + n(l + k) + " " + n(t) + " l " + n(r - k) + " " + n(t) + corner(r, t, r, t + k) +
         " l " + n(r) + " " + n(b - k) + corner(r, b, r - k, b) + " l " + n(l + k) + " " + n(b) +
         corner(l, b, l, b - k) + " l " + n(l) + " " + n(t + k) + corner(l, t, l + k, t);
}

std::string panel_shape() {
  return rounded_rect(kPanelLeft, kPanelTop, kPanelRight, kPanelBottom, kPanelRadius);
}

/** Near-black at ~75% opacity (alpha &H40&) with a faint light edge. */
std::string panel_event(const std::string& shape) {
  return "{\\an7\\pos(0,0)\\p1\\bord1.5\\shad0\\1c&H101010&\\1a&H40&\\3c&HFFFFFF&\\3a&HC0&}" +
         shape + "{\\p0}";
}

/** A filled rectangle event (progress bar parts). */
std::string bar_event(int l, int t, int r, int b, const char* colour, const char* alpha) {
  return "\n{\\an7\\pos(0,0)\\p1\\bord0\\shad0\\1c" + std::string(colour) + "\\1a" +
         alpha + "}" + rounded_rect(l, t, r, b, std::min(3, (b - t) / 2)) + "{\\p0}";
}

/** Title size that keeps long titles inside the panel. */
int title_size(const std::string& title) {
  const std::size_t len = std::max<std::size_t>(title.size(), 1);
  if (len <= kTitleFits) {
    return kTitleSize;
  }
  return std::max(kMinTitleSize, static_cast<int>(kTitleSize * kTitleFits / len));
}

}  // namespace

std::string ellipsize(const std::string& text, std::size_t max_chars) {
  std::size_t chars = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if ((static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) {
      continue;  // continuation byte
    }
    if (chars == max_chars) {
      // Cut here, leaving room for the ellipsis.
      std::size_t cut = i;
      do {
        --cut;
      } while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80);
      return text.substr(0, cut) + "\xe2\x80\xa6";
    }
    ++chars;
  }
  return text;
}

std::string format_countdown(std::int64_t seconds) {
  seconds = std::max<std::int64_t>(0, seconds);
  const auto s = seconds % 60;
  return std::to_string(seconds / 60) + (s < 10 ? ":0" : ":") + std::to_string(s);
}

std::string render_card(const CardInfo& card) {
  std::string text = panel_event(panel_shape());
  text += "\n{\\an5\\pos(640," + n(kTextCenterY) + ")\\bord0\\shad0\\q2\\fs30\\1c&HBBBBBB&}" +
          esc(upper(card.headline));
  if (card.next) {
    text += "\\N{\\fs" + n(title_size(card.next->title)) + "\\b1\\1c&HFFFFFF&}" +
            esc(card.next->title) + "{\\b0}";
    if (!card.next->episode_title.empty()) {
      text += "\\N{\\fs34}" + esc(card.next->episode_title);
    }
    text += "\\N{\\fs28\\1c&HBBBBBB&}at " + format_clock(card.next->start);
  } else if (!card.detail.empty()) {
    text += "\\N{\\fs34\\1c&HFFFFFF&}" + esc(card.detail);
  }
  const std::string footer_y = n(kPanelBottom - kFooterLift);
  const std::string footer_style = ")\\bord0\\shad0\\fs24\\1c&HA0A0A0&}";
  if (!card.channel_name.empty()) {
    text += "\n{\\an1\\pos(" + n(kPanelLeft + kFooterInset) + "," + footer_y + footer_style +
            esc(card.channel_name);
  }
  if (card.remaining) {
    text += "\n{\\an3\\pos(" + n(kPanelRight - kFooterInset) + "," + footer_y + footer_style +
            format_countdown(*card.remaining);
  }
  return text;
}

std::string render_track_card(const TrackCard& card) {
  const int x = kTrackLeft + kTrackInset;
  const int width = kTrackRight - kTrackLeft - 2 * kTrackInset;
  std::string text = panel_event(rounded_rect(kTrackLeft, kTrackTop, kTrackRight, kTrackBottom,
                                              kPanelRadius));
  // Song, artist and album, top-left aligned.
  text += "\n{\\an7\\pos(" + n(x) + "," + n(kTrackTop + 28) +
          ")\\bord0\\shad0\\q2\\fs24\\1c&HBBBBBB&}NOW PLAYING";
  const std::string title = ellipsize(card.title, 34);
  const int title_fs = std::clamp(
      kTrackTitleSize * kTrackTitleFits / std::max<int>(1, static_cast<int>(title.size())), 26,
      kTrackTitleSize);
  text += "\n{\\an7\\pos(" + n(x) + "," + n(kTrackTop + 62) + ")\\bord0\\shad0\\q2\\b1\\fs" +
          n(title_fs) + "\\1c&HFFFFFF&}" + esc(title);
  if (!card.subtitle.empty()) {
    text += "\n{\\an7\\pos(" + n(x) + "," + n(kTrackTop + 128) +
            ")\\bord0\\shad0\\q2\\fs30\\1c&HDDDDDD&}" + esc(ellipsize(card.subtitle, 30));
  }

  // Progress bar with elapsed / total underneath.
  const auto duration = std::max<std::int64_t>(card.duration, 1);
  const auto elapsed = std::clamp<std::int64_t>(card.elapsed, 0, duration);
  const int filled = static_cast<int>(width * elapsed / duration);
  text += bar_event(x, kBarTop, x + width, kBarTop + kBarHeight, "&HFFFFFF&", "&HC0&");
  if (filled > 0) {
    text += bar_event(x, kBarTop, x + filled, kBarTop + kBarHeight, "&HFFFFFF&", "&H00&");
  }
  const std::string times_y = n(kBarTop + kBarHeight + 10);
  text += "\n{\\an7\\pos(" + n(x) + "," + times_y + ")\\bord0\\shad0\\fs22\\1c&HA0A0A0&}" +
          format_countdown(elapsed);
  text += "\n{\\an9\\pos(" + n(x + width) + "," + times_y + ")\\bord0\\shad0\\fs22\\1c&HA0A0A0&}" +
          format_countdown(card.duration);

  // Up next.
  if (!card.up_next.empty()) {
    std::string lines = "{\\fs22\\1c&HBBBBBB&}UP NEXT";
    for (std::size_t i = 0; i < card.up_next.size() && i < kUpNextShown; ++i) {
      const auto& next = card.up_next[i];
      std::string line = next.title;
      if (!next.subtitle.empty()) {
        line += " \xe2\x80\x94 " + next.subtitle;
      }
      lines += "\\N{\\fs24\\1c&HFFFFFF&}" + esc(ellipsize(line, 38));
    }
    text += "\n{\\an7\\pos(" + n(x) + "," + n(kBarTop + 64) + ")\\bord0\\shad0\\q2}" + lines;
  }
  if (!card.channel_name.empty()) {
    text += "\n{\\an1\\pos(" + n(x) + "," + n(kTrackBottom - kFooterLift) +
            ")\\bord0\\shad0\\fs22\\1c&HA0A0A0&}" + esc(card.channel_name);
  }
  return text;
}

}  // namespace tv
