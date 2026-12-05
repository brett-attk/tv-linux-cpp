#pragma once

// Level mappings for third-party log sources. Kept free of mpv/GLib headers so
// they can be unit-tested in tv_core.

#include "infra/log.hpp"

#include <string_view>

namespace tv::log {

/** mpv_event_log_message::level ("fatal" .. "trace") to our level. */
Level level_from_mpv(std::string_view mpv_level);

/** The minimum level to pass to mpv_request_log_messages for `threshold`. */
const char* mpv_request_level(Level threshold);

// GLogLevelFlags bit values (stable GLib ABI; checked by static_assert in
// glib_log_bridge.cpp).
inline constexpr unsigned kGlibLevelError = 1u << 2;
inline constexpr unsigned kGlibLevelCritical = 1u << 3;
inline constexpr unsigned kGlibLevelWarning = 1u << 4;
inline constexpr unsigned kGlibLevelMessage = 1u << 5;
inline constexpr unsigned kGlibLevelInfo = 1u << 6;
inline constexpr unsigned kGlibLevelDebug = 1u << 7;

/** GLogLevelFlags to our level. */
Level level_from_glib(unsigned glib_flags);

}  // namespace tv::log
