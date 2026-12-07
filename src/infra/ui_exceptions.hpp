#pragma once

namespace tv {

/**
 * Installs the app's handler for exceptions that escape a GTK/glibmm signal
 * handler (a click, a timer, an idle callback). glibmm calls it instead of
 * letting the exception unwind through C code; it logs the error with its
 * details at ERROR and the app keeps running. Call once, on the UI thread,
 * before the main loop starts.
 */
void install_ui_exception_handler();

}  // namespace tv
