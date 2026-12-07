#include "infra/ui_exceptions.hpp"

#include "infra/log.hpp"

#include <exception>

#include <glibmm/error.h>
#include <glibmm/exceptionhandler.h>

namespace tv {
namespace {

void on_ui_exception() {
  try {
    throw;  // glibmm calls this from inside its catch block
  } catch (const Glib::Error& exc) {
    TV_LOG_ERROR(log::kUi, "Unhandled error in a UI event handler: {}", exc.what().raw());
  } catch (const std::exception& exc) {
    TV_LOG_ERROR(log::kUi, "Unhandled error in a UI event handler: {}", log::describe(exc));
  } catch (...) {
    TV_LOG_ERROR(log::kUi, "Unhandled unknown error in a UI event handler");
  }
}

}  // namespace

void install_ui_exception_handler() {
  static bool installed = false;
  if (!installed) {
    Glib::add_exception_handler(sigc::ptr_fun(&on_ui_exception));
    installed = true;
  }
}

}  // namespace tv
