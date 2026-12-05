#include "infra/log_bridges.hpp"

namespace tv::log {

Level level_from_mpv(std::string_view mpv_level) {
  if (mpv_level == "fatal") return Level::critical;
  if (mpv_level == "error") return Level::err;
  if (mpv_level == "warn") return Level::warn;
  if (mpv_level == "info") return Level::info;
  // "status" is mpv's terminal status line; "v" is mpv's verbose level.
  if (mpv_level == "status" || mpv_level == "v") return Level::debug;
  if (mpv_level == "debug" || mpv_level == "trace") return Level::trace;
  return Level::info;
}

const char* mpv_request_level(Level threshold) {
  switch (threshold) {
    case Level::trace:
      return "trace";
    case Level::debug:
      return "v";
    case Level::info:
      return "info";
    case Level::warn:
      return "warn";
    case Level::err:
      return "error";
    case Level::critical:
      return "fatal";
    default:
      return "no";
  }
}

Level level_from_glib(unsigned glib_flags) {
  if (glib_flags & kGlibLevelError) return Level::critical;
  if (glib_flags & kGlibLevelCritical) return Level::err;
  if (glib_flags & kGlibLevelWarning) return Level::warn;
  if (glib_flags & kGlibLevelMessage) return Level::info;
  // GLib hides INFO/DEBUG by default (G_MESSAGES_DEBUG); treat both as debug.
  return Level::debug;
}

}  // namespace tv::log
