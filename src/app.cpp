#include "app.hpp"

#include "infra/app_icon.hpp"
#include "infra/theme.hpp"
#include "infra/ui_exceptions.hpp"
#include "infra/log.hpp"
#include "view/main_window.hpp"

#include <csignal>

#include <glib-unix.h>

namespace tv {

TvApplication::TvApplication()
    : Gtk::Application(kAppId, Gio::APPLICATION_FLAGS_NONE) {}

void TvApplication::on_startup() {
  Gtk::Application::on_startup();
  install_ui_exception_handler();
  init_color_scheme();
  apply_app_icon();
  // Ctrl-C, `kill` and logging out end the app like closing its window does:
  // the presenter shuts down and queued saves are written before exit.
  struct Sig {
    int number;
    const char* name;
  };
  static constexpr Sig kSignals[] = {{SIGINT, "SIGINT"}, {SIGTERM, "SIGTERM"}, {SIGHUP, "SIGHUP"}};
  for (const auto& sig : kSignals) {
    g_unix_signal_add(
        sig.number,
        +[](gpointer data) -> gboolean {
          const auto* s = static_cast<const Sig*>(data);
          const auto app = Gio::Application::get_default();
          if (auto* tv_app = dynamic_cast<TvApplication*>(app.operator->())) {
            tv_app->quit_on_signal(s->name);
          }
          return G_SOURCE_CONTINUE;
        },
        const_cast<Sig*>(&sig));
  }
}

void TvApplication::quit_on_signal(const char* name) {
  TV_LOG_INFO(log::kApp, "Received {}; quitting", name);
  if (window_) {
    remove_window(*window_);
    window_.reset();  // shuts the presenter, player and controllers down
  }
  quit();
}

void TvApplication::on_activate() {
  if (!window_) {
    window_ = std::make_unique<MainWindow>();
    add_window(*window_);
    window_->show_all();
  }
  window_->present();
}

int run_app(int argc, char** argv) {
  TvApplication app;
  return app.run(argc, argv);
}

}  // namespace tv
