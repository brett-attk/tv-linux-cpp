#pragma once

namespace tv::log {

/**
 * Routes GLib/GTK log output (g_warning, g_critical, Gtk-WARNING, ...) into
 * the "gtk" logger. Call once, before GTK is initialized.
 */
void install_glib_log_bridge();

}  // namespace tv::log
