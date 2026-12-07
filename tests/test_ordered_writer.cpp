#include "infra/background.hpp"
#include "infra/ordered_writer.hpp"
#include "model/channel_store.hpp"
#include "model/persist.hpp"
#include "test_support.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <glibmm/main.h>

using namespace std::chrono_literals;

namespace {

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

/** Holds the first write of a test open until released. */
struct Gate {
  std::mutex mutex;
  std::condition_variable cv;
  bool entered = false;
  bool open = false;

  void wait_inside() {
    std::unique_lock lock(mutex);
    entered = true;
    cv.notify_all();
    cv.wait(lock, [this] { return open; });
  }
  void wait_entered() {
    std::unique_lock lock(mutex);
    cv.wait_for(lock, 2s, [this] { return entered; });
  }
  void release() {
    {
      const std::lock_guard lock(mutex);
      open = true;
    }
    cv.notify_all();
  }
};

}  // namespace

TEST_CASE("ordered writer runs only the newest queued write of a key", "[async][writer]") {
  Glib::init();
  test::TempDir dir("tv-cpp-writer-newest");
  const auto file = dir.path() / "state.json";
  tv::OrderedWriter writer;
  auto gate = std::make_shared<Gate>();
  auto ran = std::make_shared<std::vector<std::string>>();
  auto ran_mutex = std::make_shared<std::mutex>();
  auto record = [ran, ran_mutex](const std::string& name) {
    const std::lock_guard lock(*ran_mutex);
    ran->push_back(name);
  };

  writer.write("state", "state A", [gate, record, file] {
    gate->wait_inside();  // A is writing while B and C are queued behind it
    tv::write_file_atomic(file, "A", false);
    record("A");
  });
  gate->wait_entered();
  writer.write("state", "state B", [record, file] {
    tv::write_file_atomic(file, "B", false);
    record("B");
  });
  writer.write("state", "state C", [record, file] {
    tv::write_file_atomic(file, "C", false);
    record("C");
  });
  REQUIRE(writer.pending() == 3);
  gate->release();

  REQUIRE(test::pump_until([&] { return writer.pending() == 0; }, 3s));
  REQUIRE(read_file(file) == "C");  // B was superseded and never ran
  const std::lock_guard lock(*ran_mutex);
  REQUIRE(*ran == std::vector<std::string>{"A", "C"});
}

TEST_CASE("ordered writer keeps keys independent", "[async][writer]") {
  Glib::init();
  test::TempDir dir("tv-cpp-writer-keys");
  tv::OrderedWriter writer;
  writer.write("a", "file a", [p = dir.path() / "a"] { tv::write_file_atomic(p, "1", false); });
  writer.write("b", "file b", [p = dir.path() / "b"] { tv::write_file_atomic(p, "2", false); });
  REQUIRE(test::pump_until([&] { return writer.pending() == 0; }, 3s));
  REQUIRE(read_file(dir.path() / "a") == "1");
  REQUIRE(read_file(dir.path() / "b") == "2");
}

TEST_CASE("ordered writer lets a delete beat an older save", "[async][writer]") {
  Glib::init();
  test::TempDir dir("tv-cpp-writer-delete");
  const auto file = dir.path() / "channel.json";
  tv::OrderedWriter writer;
  auto gate = std::make_shared<Gate>();
  writer.write("ch", "hold", [gate] { gate->wait_inside(); });
  gate->wait_entered();
  writer.write("ch", "save", [file] { tv::write_file_atomic(file, "old", false); });
  writer.write("ch", "delete", [file] { std::filesystem::remove(file); });
  gate->release();
  REQUIRE(test::pump_until([&] { return writer.pending() == 0; }, 3s));
  REQUIRE_FALSE(std::filesystem::exists(file));
}

TEST_CASE("ordered writer reports failures on the UI thread", "[async][writer]") {
  Glib::init();
  test::LogCapture logs;
  auto life = tv::bg::Lifetime::create();
  const auto ui_thread = std::this_thread::get_id();
  std::string what;
  std::string message;
  bool on_ui = false;
  tv::OrderedWriter writer(life, [&](const std::string& w, const std::string& m) {
    what = w;
    message = m;
    on_ui = std::this_thread::get_id() == ui_thread;
  });
  writer.write("settings", "settings", [] { throw std::runtime_error("disk full"); });
  REQUIRE(test::pump_until([&] { return !message.empty(); }, 3s));
  REQUIRE(what == "settings");
  REQUIRE(message == "disk full");
  REQUIRE(on_ui);
  REQUIRE(logs.contains("Could not save settings: disk full"));

  // Once the owner is gone, failures are logged but not reported.
  message.clear();
  life->end();
  writer.write("settings", "settings", [] { throw std::runtime_error("still full"); });
  REQUIRE(test::pump_until([&] { return writer.pending() == 0; }, 3s));
  test::pump_for(50ms);
  REQUIRE(message.empty());
  REQUIRE(logs.contains("still full"));
}

TEST_CASE("channel store hands saves to its hook instead of writing", "[store][writer]") {
  test::TempDir dir("tv-cpp-store-hook");
  const auto file = dir.path() / "channels.json";
  tv::ChannelStore store(file);
  std::vector<std::string> saved;
  store.set_save_hook([&](const std::filesystem::path& path, std::string text) {
    REQUIRE(path == file);
    saved.push_back(std::move(text));
  });
  const auto before = read_file(file);
  const auto ch = store.add("News", "http://192.168.1.27:5004/auto/v2.1");
  store.set_favorite(ch.id, true);
  REQUIRE(saved.size() == 2);
  REQUIRE(read_file(file) == before);  // nothing written by the store itself
  REQUIRE(saved.back() == store.serialize());

  // What the hook received is a complete channels file.
  tv::write_file_atomic(file, saved.back(), false);
  tv::ChannelStore reloaded(file);
  REQUIRE(reloaded.list().size() == 1);
  REQUIRE(reloaded.list().front().favorite);
}
