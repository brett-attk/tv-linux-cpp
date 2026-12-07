// Entry point of tv_ui_tests: starts GTK once (on an X display: ctest runs
// this under xvfb-run), then hands over to Catch2. Without a display the
// whole run is skipped with ctest's skip code, never failed.

#include "infra/log.hpp"

#include <cstdio>
#include <cstdlib>

#include <catch2/catch_session.hpp>
#include <gtkmm.h>

int main(int argc, char** argv) {
  // Catch2 lists tests without a display (test discovery at build time).
  bool listing = false;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg.rfind("--list", 0) == 0) {
      listing = true;
    }
  }
  if (!listing) {
    ::setenv("GDK_BACKEND", "x11", 1);
    ::setenv("GTK_THEME", "Adwaita", 1);  // the same look on every machine
    ::setenv("GSETTINGS_BACKEND", "memory", 1);
    ::setenv("NO_AT_BRIDGE", "1", 1);
    if (!gtk_init_check(nullptr, nullptr)) {
      std::fprintf(stderr, "tv_ui_tests: no display; skipping (run under xvfb-run)\n");
      return 77;
    }
    Gtk::Main::init_gtkmm_internals();
  }
  return Catch::Session().run(argc, argv);
}
