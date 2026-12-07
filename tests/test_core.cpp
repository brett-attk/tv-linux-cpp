#include "model/channel_store.hpp"
#include "model/hdhomerun.hpp"
#include "model/persist.hpp"
#include "model/settings.hpp"
#include "util/apply_if_open.hpp"

#include <filesystem>
#include <cctype>
#include <fstream>
#include <system_error>

#include <catch2/catch_test_macros.hpp>

namespace fs = std::filesystem;

namespace {

struct FailSaveStore : tv::ChannelStore {
  using ChannelStore::ChannelStore;
  bool fail = false;
  void save() override {
    if (fail) {
      throw std::system_error(
          std::make_error_code(std::errc::read_only_file_system), "read-only");
    }
    ChannelStore::save();
  }
};

}  // namespace

TEST_CASE("normalize_device_url accepts host and lineup urls", "[hdhr]") {
  REQUIRE(tv::normalize_device_url("192.168.1.27") == "http://192.168.1.27");
  REQUIRE(tv::normalize_device_url("http://192.168.1.27/") == "http://192.168.1.27");
  REQUIRE(tv::normalize_device_url("http://192.168.1.27/lineup.json") ==
          "http://192.168.1.27");
  REQUIRE(tv::normalize_device_url("https://hdhomerun.local/discover.json") ==
          "https://hdhomerun.local");
}

TEST_CASE("normalize_device_url rejects blank", "[hdhr]") {
  REQUIRE_THROWS_AS(tv::normalize_device_url(""), tv::HdhrError);
}

TEST_CASE("validate_fetch_url allows http https", "[hdhr]") {
  REQUIRE(tv::validate_fetch_url("http://192.168.1.27/lineup.json") ==
          "http://192.168.1.27/lineup.json");
  REQUIRE(tv::validate_fetch_url("https://hdhomerun.local/lineup.json") ==
          "https://hdhomerun.local/lineup.json");
}

TEST_CASE("validate_fetch_url rejects non-http schemes", "[hdhr]") {
  for (const char* bad :
       {"file:///etc/passwd", "ftp://192.168.1.27/lineup.json",
        "gopher://example/x", "", "not-a-url"}) {
    REQUIRE_THROWS_AS(tv::validate_fetch_url(bad), tv::HdhrError);
  }
}

TEST_CASE("validate_fetch_url hostname allowlist", "[hdhr]") {
  REQUIRE(tv::validate_fetch_url("http://192.168.1.27:80/lineup.json",
                                 std::string("192.168.1.27")) ==
          "http://192.168.1.27:80/lineup.json");
  REQUIRE_THROWS_AS(
      tv::validate_fetch_url("http://evil.example/lineup.json",
                             std::string("192.168.1.27")),
      tv::HdhrError);
}

TEST_CASE("resolve_lineup_url ignores untrusted lineup urls", "[hdhr]") {
  auto getter = [](const std::string&, double) {
    return nlohmann::json{{"FriendlyName", "HDHR"},
                          {"LineupURL", "file:///tmp/evil.json"}};
  };
  REQUIRE(tv::resolve_lineup_url("http://192.168.1.27", 8.0, getter) ==
          "http://192.168.1.27/lineup.json");
}

TEST_CASE("resolve_lineup_url ignores cross-host lineup url", "[hdhr]") {
  auto getter = [](const std::string&, double) {
    return nlohmann::json{{"LineupURL", "http://attacker.example/lineup.json"}};
  };
  REQUIRE(tv::resolve_lineup_url("http://192.168.1.27", 8.0, getter) ==
          "http://192.168.1.27/lineup.json");
}

TEST_CASE("resolve_lineup_url accepts same-host lineup url", "[hdhr]") {
  auto getter = [](const std::string&, double) {
    return nlohmann::json{{"LineupURL", "http://192.168.1.27/lineup.json"}};
  };
  REQUIRE(tv::resolve_lineup_url("http://192.168.1.27", 8.0, getter) ==
          "http://192.168.1.27/lineup.json");
}

TEST_CASE("parse_lineup skips entries without url and marks drm", "[hdhr]") {
  nlohmann::json payload = nlohmann::json::array(
      {{{"GuideNumber", "2.1"},
        {"GuideName", "NBC"},
        {"URL", "http://192.168.1.27:5004/auto/v2.1"},
        {"Tags", "favorite"},
        {"SignalStrength", 85},
        {"SignalQuality", 140}},
       {{"GuideNumber", "4.1"},
        {"GuideName", "FOX"},
        {"URL", "http://192.168.1.27:5004/auto/v4.1"},
        {"Tags", "drm"}},
       {{"GuideNumber", "x"}, {"GuideName", "bad"}, {"URL", ""}}});
  auto channels = tv::parse_lineup(payload);
  REQUIRE(channels.size() == 2);
  REQUIRE(channels[0].display_name() == "2.1  NBC");
  REQUIRE(channels[1].display_name() == "4.1  FOX  (DRM)");
  REQUIRE(channels[1].has_drm());
  REQUIRE(channels[0].signal_strength == 85);
  REQUIRE(channels[0].signal_quality == 100);  // clamped
  REQUIRE_FALSE(channels[1].signal_strength);
  REQUIRE_FALSE(channels[1].signal_quality);
}

TEST_CASE("parse_lineup scan in progress", "[hdhr]") {
  REQUIRE_THROWS_AS(
      tv::parse_lineup(nlohmann::json{{"ScanInProgress", 1}, {"Channels", nlohmann::json::array()}}),
      tv::HdhrError);
}

TEST_CASE("apply_if_open runs when alive", "[import]") {
  std::vector<std::string> calls;
  auto result = tv::apply_if_open(false, [&](const std::string& value) {
    calls.push_back(value);
    return value;
  }, std::string("ok"));
  REQUIRE(result == "ok");
  REQUIRE(calls == std::vector<std::string>{"ok"});
}

TEST_CASE("apply_if_open skips when closed", "[import]") {
  std::vector<std::string> calls;
  auto result = tv::apply_if_open(true, [&](const std::string& value) {
    calls.push_back(value);
    return value;
  }, std::string("late"));
  REQUIRE_FALSE(result.has_value());
  REQUIRE(calls.empty());
}

TEST_CASE("try_store_write success", "[persist]") {
  auto [value, err] = tv::try_store_write<int>([] { return 42; });
  REQUIRE(value == 42);
  REQUIRE_FALSE(err.has_value());
}

TEST_CASE("try_store_write turns any exception into an error", "[persist]") {
  auto [value, err] = tv::try_store_write<int>([]() -> int {
    throw std::runtime_error("channel missing");
  });
  REQUIRE_FALSE(value);
  REQUIRE(err);
  REQUIRE(std::string(err->what()).find("channel missing") != std::string::npos);
}

TEST_CASE("try_store_write captures system_error", "[persist]") {
  auto [value, err] = tv::try_store_write<int>([]() -> int {
    throw std::system_error(std::make_error_code(std::errc::no_space_on_device),
                            "disk full");
  });
  REQUIRE_FALSE(value.has_value());
  REQUIRE(err.has_value());
}

TEST_CASE("channel store first start creates empty file", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-first";
  fs::remove_all(tmp);
  const auto path = tmp / "tv-cpp" / "channels.json";
  REQUIRE_FALSE(fs::exists(path));
  tv::ChannelStore store(path);
  REQUIRE(fs::exists(path));
  REQUIRE(store.list().empty());
  std::ifstream in(path);
  std::string content((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
  REQUIRE(content.find("\"channels\": []") != std::string::npos);
  fs::remove_all(tmp);
}

TEST_CASE("channel store roundtrip", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-roundtrip";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "channels.json";
  tv::ChannelStore store(path);
  REQUIRE(store.list().empty());
  auto added = store.add("NBC", "http://192.168.1.27:5004/auto/v2.1");
  tv::ChannelStore reloaded(path);
  auto found = reloaded.get(added.id);
  REQUIRE(found.has_value());
  REQUIRE(found->name == "NBC");
  REQUIRE_FALSE(found->favorite);
  auto neighbor = reloaded.neighbor(added.id, 1);
  REQUIRE(neighbor.has_value());
  REQUIRE(neighbor->id == added.id);
  REQUIRE(reloaded.remove(added.id));
  REQUIRE(reloaded.list().empty());
  fs::remove_all(tmp);
}

TEST_CASE("favorite persists and sorts first", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-fav";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "channels.json";
  tv::ChannelStore store(path);
  auto a = store.add("A", "http://example/a");
  auto b = store.add("B", "http://example/b");
  auto c = store.add("C", "http://example/c");
  REQUIRE(store.list()[0].name == "A");
  REQUIRE(store.list()[1].name == "B");
  REQUIRE(store.list()[2].name == "C");

  auto updated = store.set_favorite(b.id, true);
  REQUIRE(updated.has_value());
  REQUIRE(updated->favorite);
  REQUIRE(store.list()[0].name == "B");
  REQUIRE(store.list()[1].name == "A");
  REQUIRE(store.list()[2].name == "C");

  REQUIRE(store.neighbor(b.id, 1)->id == a.id);
  REQUIRE(store.neighbor(a.id, 1)->id == c.id);
  REQUIRE(store.neighbor(c.id, 1)->id == b.id);

  tv::ChannelStore reloaded(path);
  REQUIRE(reloaded.get(b.id)->favorite);
  REQUIRE(reloaded.list()[0].name == "B");

  store.set_favorite(b.id, false);
  REQUIRE(store.list()[0].name == "A");
  fs::remove_all(tmp);
}

TEST_CASE("virtual channels are grouped at the top", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-virtual-order";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  tv::ChannelStore store(tmp / "channels.json");
  auto a = store.add("A", "http://example/a");
  auto v1 = store.add("V1", tv::virtual_url("v1"));
  auto b = store.add("B", "http://example/b");
  auto v2 = store.add("V2", tv::virtual_url("v2"));
  auto m1 = store.add("M1", tv::music_url("m1"));
  auto m2 = store.add("M2", tv::music_url("m2"));
  store.set_favorite(b.id, true);
  store.set_favorite(v2.id, true);
  store.set_favorite(m2.id, true);

  std::vector<std::string> names;
  for (const auto& c : store.list()) {
    names.push_back(c.name);
  }
  // Virtual, then music, then the rest; favorites first within each group.
  REQUIRE(names == std::vector<std::string>{"V2", "V1", "M2", "M1", "B", "A"});
  REQUIRE(store.neighbor(v1.id, 1)->id == m2.id);  // Next crosses into music
  REQUIRE(store.neighbor(m1.id, 1)->id == b.id);   // and into the rest
  REQUIRE(store.neighbor(v2.id, -1)->id == a.id);  // and wraps around
  fs::remove_all(tmp);
}

TEST_CASE("add surfaces error via try_store_write and rolls back", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-add-fail";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "channels.json";
  FailSaveStore store(path);
  store.fail = true;
  auto [channel, err] = tv::try_store_write<tv::Channel>(
      [&] { return store.add("NBC", "http://192.168.1.27:5004/auto/v2.1"); });
  REQUIRE_FALSE(channel.has_value());
  REQUIRE(err.has_value());
  REQUIRE(store.list().empty());
  fs::remove_all(tmp);
}

TEST_CASE("update rolls back on save failure", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-update-fail";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "channels.json";
  tv::ChannelStore seed(path);
  auto channel = seed.add("NBC", "http://example/a");

  struct FailUpdateStore : tv::ChannelStore {
    using ChannelStore::ChannelStore;
    explicit FailUpdateStore(fs::path p) : ChannelStore(std::move(p)) {}
    bool fail = false;
    void save() override {
      if (fail) {
        throw std::system_error(
            std::make_error_code(std::errc::read_only_file_system), "read-only");
      }
      ChannelStore::save();
    }
  };

  FailUpdateStore store(path);
  store.fail = true;
  REQUIRE_THROWS_AS(store.update(channel.id, "CBS", "http://example/b"),
                    std::system_error);
  auto found = store.get(channel.id);
  REQUIRE(found.has_value());
  REQUIRE(found->name == "NBC");
  REQUIRE(found->url == "http://example/a");
  fs::remove_all(tmp);
}

TEST_CASE("settings first start and roundtrip", "[settings]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-settings";
  fs::remove_all(tmp);
  const auto path = tmp / "tv-cpp" / "settings.json";
  REQUIRE_FALSE(fs::exists(path));
  auto settings = tv::AppSettings::load(path);
  REQUIRE(fs::exists(path));
  REQUIRE(settings.osc_enabled);

  tv::AppSettings no_osc;
  no_osc.osc_enabled = false;
  no_osc.save(path);
  REQUIRE_FALSE(tv::AppSettings::load(path).osc_enabled);
  fs::remove_all(tmp);
}

TEST_CASE("settings keep guide_enabled and survive bad files", "[settings]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-settings-bad";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "settings.json";

  tv::AppSettings off;
  off.guide_enabled = false;
  off.save(path);
  REQUIRE_FALSE(tv::AppSettings::load(path).guide_enabled);
  REQUIRE(tv::AppSettings::load(path).osc_enabled);

  { std::ofstream(path) << "[1, 2]"; }  // not an object
  REQUIRE(tv::AppSettings::load(path).guide_enabled);
  { std::ofstream(path) << "{broken"; }  // not JSON
  REQUIRE(tv::AppSettings::load(path).osc_enabled);
  { std::ofstream(path) << R"({"osc_enabled": false})"; }  // older file
  const auto old = tv::AppSettings::load(path);
  REQUIRE_FALSE(old.osc_enabled);
  REQUIRE(old.guide_enabled);

  // Saving into a path that is a directory fails loudly.
  fs::create_directories(tmp / "dir.json");
  REQUIRE_THROWS_AS(tv::AppSettings{}.save(tmp / "dir.json"), std::system_error);
  fs::remove_all(tmp);
}

TEST_CASE("settings keep guide consent per device, off by default", "[settings]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-settings-consent";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "settings.json";

  tv::AppSettings settings;
  REQUIRE_FALSE(settings.guide_consent_for("http://192.168.1.27"));
  settings.guide_consent["http://192.168.1.27"] = true;
  settings.guide_consent["http://192.168.1.28"] = false;
  settings.save(path);
  const auto loaded = tv::AppSettings::load(path);
  REQUIRE(loaded.guide_consent_for("http://192.168.1.27"));
  REQUIRE_FALSE(loaded.guide_consent_for("http://192.168.1.28"));
  REQUIRE_FALSE(loaded.guide_consent_for("http://192.168.1.29"));  // never asked

  // Older files have no answers; junk values are ignored.
  { std::ofstream(path) << R"({"guide_consent": {"http://a": "yes", "http://b": true}})"; }
  const auto messy = tv::AppSettings::load(path);
  REQUIRE_FALSE(messy.guide_consent_for("http://a"));
  REQUIRE(messy.guide_consent_for("http://b"));
  fs::remove_all(tmp);
}

TEST_CASE("channel store loads legacy and messy files", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-store-messy";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  const auto path = tmp / "channels.json";

  // Bare array (older format), junk entries skipped, missing ids generated.
  {
    std::ofstream(path) << R"([
      {"name":" A ","url":" http://h/a ","id":"a1","favorite":true},
      {"name":"B","url":"http://h/b"},
      {"name":"","url":"http://h/c"},
      {"name":"D"},
      42
    ])";
  }
  tv::ChannelStore store(path);
  REQUIRE(store.list().size() == 2);
  REQUIRE(store.get("a1")->name == "A");
  REQUIRE(store.get("a1")->url == "http://h/a");
  REQUIRE_FALSE(store.list()[1].id.empty());

  // Unknown shapes and broken JSON load as empty and rewrite a clean file.
  { std::ofstream(path) << R"({"other": 1})"; }
  REQUIRE(tv::ChannelStore(path).list().empty());
  { std::ofstream(path) << "{broken"; }
  REQUIRE(tv::ChannelStore(path).list().empty());
  std::ifstream in(path);
  const std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
  REQUIRE(content.find("\"channels\": []") != std::string::npos);
  fs::remove_all(tmp);
}

TEST_CASE("channel store lookups and navigation", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-store-nav";
  fs::remove_all(tmp);
  tv::ChannelStore store(tmp / "channels.json");
  REQUIRE_FALSE(store.neighbor("x", 1));
  const auto a = store.add("A", "http://h/a");
  const auto b = store.add("B", "http://h/b");
  const auto c = store.add("C", "http://h/c");

  REQUIRE(store.index_of(b.id) == 1);
  REQUIRE(store.index_of("missing") == -1);
  REQUIRE_FALSE(store.get("missing"));
  REQUIRE(store.neighbor(a.id, 1)->id == b.id);
  REQUIRE(store.neighbor(a.id, -1)->id == c.id);  // wraps
  REQUIRE(store.neighbor("missing", 1)->id == a.id);
  REQUIRE_FALSE(store.update("missing", "x", "y"));
  REQUIRE_FALSE(store.set_favorite("missing", true));
  REQUIRE_FALSE(store.remove("missing"));
  REQUIRE(store.remove(b.id));
  REQUIRE(store.list().size() == 2);
  fs::remove_all(tmp);
}

TEST_CASE("favorite and remove roll back on save failure", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-store-rollback";
  fs::remove_all(tmp);
  fs::create_directories(tmp);
  FailSaveStore store(tmp / "channels.json");
  const auto a = store.add("A", "http://h/a");
  store.fail = true;
  REQUIRE_THROWS_AS(store.set_favorite(a.id, true), std::system_error);
  REQUIRE_FALSE(store.get(a.id)->favorite);
  REQUIRE_THROWS_AS(store.remove(a.id), std::system_error);
  REQUIRE(store.get(a.id));
  fs::remove_all(tmp);
}

TEST_CASE("channel store save reports an unwritable location", "[store]") {
  const auto tmp = fs::temp_directory_path() / "tv-cpp-test-store-unwritable";
  fs::remove_all(tmp);
  fs::create_directories(tmp / "channels.json");  // a directory, not a file
  tv::ChannelStore store(tmp / "channels.json");  // load fails, rewrite fails: logged
  REQUIRE(store.list().empty());
  REQUIRE_THROWS_AS(store.add("A", "http://h/a"), std::system_error);
  REQUIRE(store.list().empty());
  fs::remove_all(tmp);
}

TEST_CASE("the built version matches the VERSION file", "[version]") {
  std::ifstream in(std::string(TV_CPP_SOURCE_DIR) + "/VERSION");
  REQUIRE(in);
  std::string version;
  std::getline(in, version);
  while (!version.empty() && std::isspace(static_cast<unsigned char>(version.back()))) {
    version.pop_back();
  }
  REQUIRE(version == TV_CPP_VERSION);
  // It goes into a quoted HTTP header value (Jellyfin's Version="..."): keep it plain.
  for (const char c : version) {
    REQUIRE((std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-'));
  }
}
