#include "app.hpp"
#include "infra/app_icon.hpp"
#include "infra/background.hpp"
#include "infra/glib_log_bridge.hpp"
#include "infra/log.hpp"
#include "infra/paths.hpp"
#include "infra/perf.hpp"

#include <chrono>
#include <clocale>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

#include <curl/curl.h>
#include <gtk/gtk.h>
#include <mpv/client.h>

namespace {

namespace log = tv::log;
namespace bg = tv::bg;

/** Builds the logging config from TV_CPP_LOG and the command line (CLI wins). */
log::Config logging_config(int& argc, char** argv,
                           std::optional<std::string>& problem) {
  log::Config config;
  if (const char* env = std::getenv("TV_CPP_LOG"); env && env[0] != '\0') {
    try {
      config.levels = log::parse_level_spec(env);
    } catch (const std::invalid_argument& exc) {
      problem = std::string("Ignoring invalid TV_CPP_LOG: ") + exc.what();
    }
    // Asking for a level via the environment is a debugging session: echo to
    // stderr even when it is not a terminal.
    config.console = true;
  }
  const auto cli = log::consume_cli_args(argc, argv);
  if (cli.error) {
    problem = *cli.error;
  }
  if (cli.verbose) {
    config.console = true;
    if (!cli.levels.global && !config.levels.global) {
      config.levels.global = log::Level::debug;
    }
  }
  config.levels.merge(cli.levels);
  return config;
}

void log_startup() {
  TV_LOG_INFO(log::kApp, "Starting tv-cpp {} (log: {})", TV_CPP_VERSION,
              log::file_path().string());
  const unsigned long mpv_api = mpv_client_api_version();
  TV_LOG_INFO(log::kApp, "gtk {}.{}.{}, libmpv client API {}.{}, {}, spdlog {}.{}.{}",
              gtk_get_major_version(), gtk_get_minor_version(),
              gtk_get_micro_version(), mpv_api >> 16, mpv_api & 0xffff,
              curl_version(), SPDLOG_VER_MAJOR, SPDLOG_VER_MINOR,
              SPDLOG_VER_PATCH);
  TV_LOG_DEBUG(log::kApp, "config dir {}, state dir {}, GDK_BACKEND={}",
               tv::Paths::config_dir().string(), tv::Paths::state_dir().string(),
               std::getenv("GDK_BACKEND") ? std::getenv("GDK_BACKEND") : "");
  std::error_code ec;
  const auto legacy = tv::Paths::legacy_error_log_file();
  if (std::filesystem::exists(legacy, ec)) {
    TV_LOG_INFO(log::kApp,
                "{} is from an older version and is no longer written; it can "
                "be deleted",
                legacy.string());
  }
}

}  // namespace

int main(int argc, char** argv) {
  // Prefer X11 so mpv can embed via window id (needed under Wayland).
  setenv("GDK_BACKEND", "x11", 0);
  // libmpv requires the C numeric locale.
  setenv("LC_NUMERIC", "C", 1);
  setlocale(LC_NUMERIC, "C");

  tv::perf::mark_start();
  g_set_application_name(tv::kAppDisplayName);

  log::set_thread_name("tv-cpp");
  std::optional<std::string> config_problem;
  log::init(logging_config(argc, argv, config_problem));
  log::install_terminate_handler();
  log::install_glib_log_bridge();
  log_startup();
  if (config_problem) {
    TV_LOG_WARN(log::kApp, "{}", *config_problem);
  }

  int status = 1;
  try {
    // Default icon is applied after GTK init inside run_app via startup.
    status = tv::run_app(argc, argv);
    TV_LOG_INFO(log::kApp, "tv-cpp exiting with status {}", status);
  } catch (const std::exception& exc) {
    TV_LOG_CRITICAL(log::kApp, "tv-cpp exited with an unhandled error: {}",
                    log::describe(exc));
    std::cerr << "Fatal: " << exc.what() << '\n';
  }
  // Give background tasks (network, cache writes) a moment to finish so none
  // is still logging or inside libcurl while the process tears down.
  if (!bg::wait_for_idle(std::chrono::seconds(2))) {
    TV_LOG_WARN(log::kApp, "{} background task(s) still running at exit",
                bg::in_flight());
    bg::note_unclean_shutdown("background tasks still running");
  }
  if (bg::unclean_shutdown()) {
    log::flush();
    std::_Exit(status);  // skip static destructors; threads may still run
  }
  log::shutdown();
  return status;
}
