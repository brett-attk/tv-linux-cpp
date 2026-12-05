#include "infra/glib_log_bridge.hpp"

#include "infra/log.hpp"
#include "infra/log_bridges.hpp"

#include <cstring>
#include <string_view>

#include <glib.h>

namespace tv::log {
namespace {

static_assert(G_LOG_LEVEL_ERROR == kGlibLevelError);
static_assert(G_LOG_LEVEL_CRITICAL == kGlibLevelCritical);
static_assert(G_LOG_LEVEL_WARNING == kGlibLevelWarning);
static_assert(G_LOG_LEVEL_MESSAGE == kGlibLevelMessage);
static_assert(G_LOG_LEVEL_INFO == kGlibLevelInfo);
static_assert(G_LOG_LEVEL_DEBUG == kGlibLevelDebug);

std::string_view field_text(const GLogField& field) {
  if (!field.value) {
    return {};
  }
  const auto* text = static_cast<const char*>(field.value);
  return field.length < 0 ? std::string_view(text)
                          : std::string_view(text, static_cast<size_t>(field.length));
}

GLogWriterOutput write_to_log(GLogLevelFlags flags, const GLogField* fields,
                              gsize n_fields, gpointer) {
  static spdlog::logger* const logger = get(kGtk).get();
  const Level lvl = level_from_glib(static_cast<unsigned>(flags));
  if (logger->should_log(lvl)) {
    std::string_view domain = "default";
    std::string_view message;
    for (gsize i = 0; i < n_fields; ++i) {
      if (std::strcmp(fields[i].key, "GLIB_DOMAIN") == 0) {
        domain = field_text(fields[i]);
      } else if (std::strcmp(fields[i].key, "MESSAGE") == 0) {
        message = field_text(fields[i]);
      }
    }
    logger->log(lvl, "{}: {}", domain, message);
  }
  if (flags & (G_LOG_FLAG_FATAL | G_LOG_LEVEL_ERROR)) {
    // GLib aborts after a fatal message; make sure it reached the file.
    flush();
  }
  return G_LOG_WRITER_HANDLED;
}

}  // namespace

void install_glib_log_bridge() {
  g_log_set_writer_func(write_to_log, nullptr, nullptr);
}

}  // namespace tv::log
