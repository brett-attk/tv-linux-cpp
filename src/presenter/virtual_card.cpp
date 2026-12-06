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

/** ASS drawing of the panel: a rectangle with rounded corners. */
std::string panel_shape() {
  const int l = kPanelLeft, r = kPanelRight, t = kPanelTop, b = kPanelBottom;
  const int k = kPanelRadius;
  auto corner = [](int cx, int cy, int ex, int ey) {
    return " b " + n(cx) + " " + n(cy) + " " + n(cx) + " " + n(cy) + " " + n(ex) + " " + n(ey);
  };
  return "m " + n(l + k) + " " + n(t) + " l " + n(r - k) + " " + n(t) + corner(r, t, r, t + k) +
         " l " + n(r) + " " + n(b - k) + corner(r, b, r - k, b) + " l " + n(l + k) + " " + n(b) +
         corner(l, b, l, b - k) + " l " + n(l) + " " + n(t + k) + corner(l, t, l + k, t);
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

std::string format_countdown(std::int64_t seconds) {
  seconds = std::max<std::int64_t>(0, seconds);
  const auto s = seconds % 60;
  return std::to_string(seconds / 60) + (s < 10 ? ":0" : ":") + std::to_string(s);
}

std::string render_card(const CardInfo& card) {
  // Panel: near-black at ~75% opacity (alpha &H40&), with a faint light edge.
  std::string text =
      "{\\an7\\pos(0,0)\\p1\\bord1.5\\shad0\\1c&H101010&\\1a&H40&\\3c&HFFFFFF&\\3a&HC0&}" +
      panel_shape() + "{\\p0}";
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

}  // namespace tv
