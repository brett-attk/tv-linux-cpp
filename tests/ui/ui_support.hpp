#pragma once

// Helpers for driving real gtkmm widgets the way a person does: find what is
// on screen by its text, click it, and read what it shows. Widgets are found
// by walking the widget tree (internal children included), never by poking
// at private members, so the tests follow user-visible behaviour.

#include "../test_support.hpp"

#include <chrono>
#include <exception>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <gtkmm.h>

namespace ui {

using namespace std::chrono_literals;

/** Lets GTK run (draw, lay out, deliver posted results) for `duration`. */
inline void pump(std::chrono::milliseconds duration = 30ms) { test::pump_for(duration); }

/** A label or button text without its mnemonic underscores. */
inline std::string plain(const Glib::ustring& text) {
  std::string out;
  for (char c : text.raw()) {
    if (c != '_') {
      out.push_back(c);
    }
  }
  return out;
}

namespace detail {
inline void walk(GtkWidget* widget, const std::function<void(Gtk::Widget&)>& visit) {
  if (auto* w = Glib::wrap(widget)) {
    visit(*w);
  }
  if (GTK_IS_CONTAINER(widget)) {
    gtk_container_forall(
        GTK_CONTAINER(widget),
        [](GtkWidget* child, gpointer data) {
          walk(child, *static_cast<const std::function<void(Gtk::Widget&)>*>(data));
        },
        const_cast<std::function<void(Gtk::Widget&)>*>(&visit));
  }
}
}  // namespace detail

/** Every widget of type T under `root` (root included), in tree order. */
template <typename T>
std::vector<T*> all(Gtk::Widget& root) {
  std::vector<T*> out;
  detail::walk(root.gobj(), [&](Gtk::Widget& w) {
    if (auto* t = dynamic_cast<T*>(&w)) {
      out.push_back(t);
    }
  });
  return out;
}

/** True if `w` and all its parents are visible (what a person could see). */
inline bool showing(Gtk::Widget& w) {
  for (Gtk::Widget* p = &w; p; p = p->get_parent()) {
    if (!p->get_visible()) {
      return false;
    }
  }
  return true;
}

/** The visible button whose text (or tooltip, for icon buttons) is `text`. */
inline Gtk::Button* button(Gtk::Widget& root, const std::string& text) {
  for (auto* b : all<Gtk::Button>(root)) {
    if (!showing(*b)) {
      continue;
    }
    if (plain(b->get_label()) == text || b->get_tooltip_text() == text) {
      return b;
    }
    for (auto* l : all<Gtk::Label>(*b)) {
      if (plain(l->get_text()) == text) {
        return b;
      }
    }
  }
  return nullptr;
}

/** Clicks the visible button `text`; fails the test if there is none or it is greyed out. */
inline void click(Gtk::Widget& root, const std::string& text) {
  auto* b = button(root, text);
  INFO("button: " << text);
  REQUIRE(b != nullptr);
  REQUIRE(b->is_sensitive());
  b->clicked();
}

/** Every visible label's text under `root`, joined by newlines. */
inline std::string text_of(Gtk::Widget& root) {
  std::string out;
  for (auto* l : all<Gtk::Label>(root)) {
    if (showing(*l) && !l->get_text().empty()) {
      out += plain(l->get_text()) + "\n";
    }
  }
  return out;
}

/** The rows of every visible combo box under `root`, joined by newlines. */
inline std::string combo_items(Gtk::Widget& root) {
  std::string out;
  for (auto* combo : all<Gtk::ComboBox>(root)) {
    if (!showing(*combo)) {
      continue;
    }
    auto model = combo->get_model();
    if (!model) {
      continue;
    }
    for (const auto& row : model->children()) {
      Glib::ustring value;
      row.get_value(0, value);
      out += value.raw() + "\n";
    }
  }
  return out;
}

/** True if a visible combo box under `root` offers `text`. */
inline bool offers(Gtk::Widget& root, const std::string& text) {
  return combo_items(root).find(text) != std::string::npos;
}

/** True if a visible label under `root` contains `text`. */
inline bool shows(Gtk::Widget& root, const std::string& text) {
  return text_of(root).find(text) != std::string::npos;
}

/** The first visible label containing `text`. */
inline Gtk::Label* label_with(Gtk::Widget& root, const std::string& text) {
  for (auto* l : all<Gtk::Label>(root)) {
    if (showing(*l) && plain(l->get_text()).find(text) != std::string::npos) {
      return l;
    }
  }
  return nullptr;
}

/** The visible radio or check button labelled `text`. */
template <typename T = Gtk::ToggleButton>
T* toggle(Gtk::Widget& root, const std::string& text) {
  for (auto* t : all<T>(root)) {
    if (!showing(*t)) {
      continue;
    }
    if (plain(t->get_label()) == text) {
      return t;
    }
    for (auto* l : all<Gtk::Label>(*t)) {
      if (plain(l->get_text()) == text) {
        return t;
      }
    }
  }
  return nullptr;
}

/** The entry in the form row labelled `label` ("Address:"), or null. */
inline Gtk::Entry* field(Gtk::Widget& root, const std::string& label) {
  for (auto* grid : all<Gtk::Grid>(root)) {
    for (auto* child : grid->get_children()) {
      auto* l = dynamic_cast<Gtk::Label*>(child);
      if (!l || plain(l->get_text()) != label || !showing(*l)) {
        continue;
      }
      int left = 0;
      int top = 0;
      gtk_container_child_get(GTK_CONTAINER(grid->gobj()), child->gobj(), "left-attach", &left,
                              "top-attach", &top, nullptr);
      if (auto* w = grid->get_child_at(left + 1, top)) {
        if (auto* e = dynamic_cast<Gtk::Entry*>(w)) {
          return e;
        }
        auto entries = all<Gtk::Entry>(*w);
        if (!entries.empty()) {
          return entries.front();
        }
      }
    }
  }
  return nullptr;
}

/** Pumps until `done()`; the limit is stretched in sanitizer runs. */
inline bool wait_for(const std::function<bool()>& done, std::chrono::milliseconds limit = 3s) {
  return test::pump_until(done, limit);
}

/** The visible dialogs on screen now. */
inline std::vector<Gtk::Dialog*> dialogs() {
  std::vector<Gtk::Dialog*> out;
  for (auto* w : Gtk::Window::list_toplevels()) {
    if (auto* d = dynamic_cast<Gtk::Dialog*>(w); d && d->get_visible()) {
      out.push_back(d);
    }
  }
  return out;
}

/**
 * For code that opens a modal dialog and waits in run(): calls `open`, and
 * once a new dialog is on screen runs `handle` on it (which should end it,
 * usually with response()). If nothing ends it in time, the test fails and
 * the dialog is cancelled so the run cannot hang.
 */
inline void with_dialog(const std::function<void()>& open,
                        const std::function<void(Gtk::Dialog&)>& handle,
                        std::chrono::milliseconds limit = 10s) {
  std::set<Gtk::Dialog*> before;
  for (auto* d : dialogs()) {
    before.insert(d);
  }
  bool handled = false;
  bool timed_out = false;
  std::exception_ptr failure;  // a failed check inside `handle`, rethrown below
  const auto deadline = std::chrono::steady_clock::now() + test::scaled(limit);
  sigc::connection poll = Glib::signal_timeout().connect(
      [&] {
        for (auto* d : dialogs()) {
          if (!before.count(d) && d->get_mapped()) {
            handled = true;
            try {
              handle(*d);
            } catch (...) {
              // Never let a test failure unwind through GTK: end the dialog.
              failure = std::current_exception();
              d->response(Gtk::RESPONSE_CANCEL);
            }
            return false;
          }
        }
        if (std::chrono::steady_clock::now() > deadline) {
          timed_out = true;
          for (auto* d : dialogs()) {
            if (!before.count(d)) {
              d->response(Gtk::RESPONSE_CANCEL);
            }
          }
          return false;
        }
        return true;
      },
      20);
  open();
  poll.disconnect();
  if (failure) {
    std::rethrow_exception(failure);
  }
  REQUIRE_FALSE(timed_out);
  REQUIRE(handled);
}

/** Width and height a window has been given. */
inline std::pair<int, int> size_of(Gtk::Window& w) {
  return {w.get_allocated_width(), w.get_allocated_height()};
}

}  // namespace ui
