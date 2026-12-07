#include "infra/background.hpp"
#include "infra/ui_exceptions.hpp"
#include "infra/ui_watchdog.hpp"
#include "test_support.hpp"

#include <atomic>
#include <future>
#include <stdexcept>
#include <thread>

#include <catch2/catch_test_macros.hpp>

using namespace std::chrono_literals;
namespace bg = tv::bg;

TEST_CASE("bg::run works off the UI thread and posts back to it", "[async]") {
  test::LogCapture logs;
  auto life = bg::Lifetime::create();
  const auto ui_thread = std::this_thread::get_id();
  std::thread::id worker_thread;
  std::thread::id callback_thread;
  bool done = false;

  bg::run("t-roundtrip", [&, life] {
    worker_thread = std::this_thread::get_id();
    bg::post(life, [&] {
      callback_thread = std::this_thread::get_id();
      done = true;
    });
  });
  REQUIRE(test::pump_until([&] { return done; }));
  REQUIRE(worker_thread != ui_thread);
  REQUIRE(callback_thread == ui_thread);
  REQUIRE(bg::wait_for_idle(test::scaled(1s)));
  REQUIRE(logs.contains("Background task 't-roundtrip' finished in"));
}

TEST_CASE("bg::post drops callbacks once the owner is gone", "[async]") {
  auto life = bg::Lifetime::create();
  bool ran = false;
  bg::post(life, [&] { ran = true; });
  life->end();
  test::pump_for(50ms);
  REQUIRE_FALSE(ran);

  bg::post(nullptr, [&] { ran = true; });
  test::pump_for(20ms);
  REQUIRE_FALSE(ran);
}

TEST_CASE("bg::run contains exceptions from workers and callbacks", "[async]") {
  test::LogCapture logs;
  auto life = bg::Lifetime::create();
  bg::run("t-throws", [] { throw std::runtime_error("worker exploded"); });
  bg::run("t-throws-odd", [] { throw 42; });
  REQUIRE(bg::wait_for_idle(test::scaled(1s)));
  bool after = false;
  bg::post(life, [] { throw std::runtime_error("callback exploded"); });
  bg::post(life, [] { throw 7; });
  bg::post(life, [&] { after = true; });
  REQUIRE(test::pump_until([&] { return after; }));

  REQUIRE(logs.contains("Background task 't-throws' failed: worker exploded"));
  REQUIRE(logs.contains("Background task 't-throws-odd' failed with an unknown error"));
  REQUIRE(logs.contains("UI callback from a background task failed: callback exploded"));
  REQUIRE(logs.contains("UI callback from a background task failed"));
}

TEST_CASE("bg::wait_for_idle reports tasks still running", "[async]") {
  std::promise<void> release;
  auto gate = release.get_future().share();
  bg::run("t-blocked", [gate] { gate.wait(); });
  REQUIRE(bg::in_flight() >= 1);
  REQUIRE_FALSE(bg::wait_for_idle(30ms));
  release.set_value();
  REQUIRE(bg::wait_for_idle(test::scaled(1s)));
  REQUIRE(bg::in_flight() == 0);
}

TEST_CASE("unclean shutdown is recorded once", "[async]") {
  test::LogCapture logs;
  REQUIRE_FALSE(bg::unclean_shutdown());
  bg::note_unclean_shutdown("first reason");
  bg::note_unclean_shutdown("second reason");
  REQUIRE(bg::unclean_shutdown());
  REQUIRE(logs.contains("Unclean shutdown: first reason"));
  REQUIRE_FALSE(logs.contains("second reason"));
}

TEST_CASE("UI watchdog reports a blocked main loop", "[async][watchdog]") {
  test::LogCapture logs;
  Glib::init();
  tv::UiWatchdog dog(120ms, 20ms);
  test::pump_for(150ms);  // healthy: heartbeats arrive
  REQUIRE(dog.stalls() == 0);

  std::this_thread::sleep_for(350ms);  // block the "UI thread"
  test::pump_until([&] { return logs.contains("responsive again"); }, 1s);

  REQUIRE(dog.stalls() == 1);
  REQUIRE(logs.contains("UI thread unresponsive for"));
  REQUIRE(logs.contains("UI thread responsive again after"));
}

TEST_CASE("UI watchdog measures short hitches against its budget", "[async][watchdog]") {
  Glib::init();
  tv::UiWatchdog dog(1000ms, 10ms, 50ms);
  test::pump_for(100ms);
  dog.reset_lateness();
  test::pump_for(100ms);  // healthy: nothing over budget
  REQUIRE(dog.late_beats() == 0);
  REQUIRE(dog.max_late_ms() < 50);

  std::this_thread::sleep_for(120ms);  // a hitch too short to warn about
  test::pump_for(50ms);
  REQUIRE(dog.stalls() == 0);
  REQUIRE(dog.late_beats() == 1);
  REQUIRE(dog.max_late_ms() >= 100);

  dog.reset_lateness();
  REQUIRE(dog.late_beats() == 0);
  REQUIRE(dog.max_late_ms() == 0);
  REQUIRE(dog.budget() == 50ms);
}

TEST_CASE("exceptions escaping a UI handler are logged and the loop goes on",
          "[async][exceptions]") {
  test::LogCapture logs;
  Glib::init();
  tv::install_ui_exception_handler();
  tv::install_ui_exception_handler();  // idempotent
  bool after = false;
  Glib::signal_idle().connect_once([] { throw std::runtime_error("handler broke"); });
  Glib::signal_idle().connect_once([&] { after = true; });
  REQUIRE(test::pump_until([&] { return after; }, 1s));
  REQUIRE(logs.contains("Unhandled error in a UI event handler: "));
  REQUIRE(logs.contains("handler broke"));
}

TEST_CASE("deferred UI callbacks are skipped once their owner is gone", "[async][after]") {
  test::LogCapture logs;
  Glib::init();
  auto life = tv::bg::Lifetime::create();
  int idle_runs = 0;
  int timed_runs = 0;
  tv::bg::after(life, {}, [&] { ++idle_runs; });
  tv::bg::after(life, 30ms, [&] { ++timed_runs; });
  tv::bg::after(life, {}, [] { throw std::runtime_error("deferred broke"); });
  REQUIRE(test::pump_until([&] { return timed_runs == 1; }, 1s));
  REQUIRE(idle_runs == 1);
  REQUIRE(logs.contains("Deferred UI callback failed: "));

  tv::bg::after(life, 20ms, [&] { ++timed_runs; });
  life->end();  // the owner goes away before the timer fires
  test::pump_for(60ms);
  REQUIRE(timed_runs == 1);
}
