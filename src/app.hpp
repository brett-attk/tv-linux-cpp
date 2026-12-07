#pragma once

namespace tv {
/** Name shown to users (window title, About, launcher). The internal id stays "tv-cpp". */
inline constexpr const char* kAppDisplayName = "Bun-Bun TV App";
}  // namespace tv

#include <memory>

#include <gtkmm.h>

namespace tv {

class MainWindow;

class TvApplication : public Gtk::Application {
 public:
  static constexpr const char* kAppId = "com.project.tv.cpp";

  TvApplication();

 protected:
  void on_startup() override;
  void on_activate() override;

 private:
  /** SIGINT/SIGTERM/SIGHUP: close the window and quit normally, so saves finish. */
  void quit_on_signal(const char* name);

  std::unique_ptr<MainWindow> window_;
};

int run_app(int argc, char** argv);

}  // namespace tv
