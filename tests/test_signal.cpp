#include "model/hdhr_signal.hpp"

#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

using nlohmann::json;
using tv::SignalBars;
using tv::SignalColor;
using tv::SignalReading;

TEST_CASE("bars_for uses the weaker of strength and quality", "[signal]") {
  REQUIRE(tv::bars_for({100, 100, false}) == SignalBars::Excellent);
  REQUIRE(tv::bars_for({90, 95, false}) == SignalBars::Excellent);
  REQUIRE(tv::bars_for({100, 89, false}) == SignalBars::Good);
  REQUIRE(tv::bars_for({80, 100, false}) == SignalBars::Good);
  REQUIRE(tv::bars_for({79, 100, false}) == SignalBars::Ok);
  REQUIRE(tv::bars_for({76, 76, false}) == SignalBars::Ok);
  REQUIRE(tv::bars_for({70, 99, false}) == SignalBars::Ok);
  REQUIRE(tv::bars_for({100, 69, false}) == SignalBars::Weak);
  REQUIRE(tv::bars_for({50, 50, false}) == SignalBars::Weak);
  REQUIRE(tv::bars_for({49, 100, false}) == SignalBars::None);
  REQUIRE(tv::bars_for({0, 0, false}) == SignalBars::None);
}

TEST_CASE("signal colours", "[signal]") {
  REQUIRE(tv::color_for(SignalBars::Excellent) == SignalColor::Good);
  REQUIRE(tv::color_for(SignalBars::Good) == SignalColor::Good);
  REQUIRE(tv::color_for(SignalBars::Ok) == SignalColor::Mid);
  REQUIRE(tv::color_for(SignalBars::Weak) == SignalColor::Bad);
  REQUIRE(tv::color_for(SignalBars::None) == SignalColor::Bad);
}

TEST_CASE("signal tooltip says where the numbers came from", "[signal]") {
  REQUIRE(tv::signal_tooltip({85, 79, false}) == "Signal 85% · Quality 79% (last scan)");
  REQUIRE(tv::signal_tooltip({100, 98, true}) == "Signal 100% · Quality 98% (live)");
  REQUIRE(tv::no_signal_tooltip() ==
          "No signal (the HDHomeRun reports no status for this channel)");
}

TEST_CASE("parse_tuner_status reads tuned channels only", "[signal]") {
  // Shape of the real device's status.json.
  const json payload = json::parse(R"([
    {"Resource":"tuner0","VctNumber":"5.3","VctName":"Story","Frequency":587000000,
     "SignalStrengthPercent":100,"SignalQualityPercent":97,"SymbolQualityPercent":100,
     "TargetIP":"192.168.1.172","NetworkRate":1102080},
    {"Resource":"tuner1"},
    {"Resource":"tuner2","VctNumber":"","SignalStrengthPercent":50,"SignalQualityPercent":50},
    {"Resource":"tuner3","VctNumber":"7.1","SignalStrengthPercent":"x"},
    "junk"
  ])");
  const auto live = tv::parse_tuner_status(payload);
  REQUIRE(live.size() == 1);
  REQUIRE(live.at("5.3").strength == 100);
  REQUIRE(live.at("5.3").quality == 97);
  REQUIRE(live.at("5.3").live);

  REQUIRE_THROWS_AS(tv::parse_tuner_status(json::object()), tv::HdhrError);
}

TEST_CASE("fetch_scan_signals reads lineup levels", "[signal]") {
  std::vector<std::string> requested;
  const auto scan = tv::fetch_scan_signals(
      "http://192.168.1.27", 5.0, [&](const std::string& url, double) -> json {
        requested.push_back(url);
        if (url == "http://192.168.1.27/discover.json") {
          return {{"LineupURL", "http://192.168.1.27/lineup.json"}};
        }
        return json::parse(R"([
          {"GuideNumber":"2.1","URL":"http://192.168.1.27:5004/auto/v2.1",
           "SignalStrength":85,"SignalQuality":79},
          {"GuideNumber":"4.1","URL":"http://192.168.1.27:5004/auto/v4.1"},
          {"GuideNumber":"5.1","URL":"http://192.168.1.27:5004/auto/v5.1",
           "SignalStrength":91}
        ])");
      });
  REQUIRE(requested.back() == "http://192.168.1.27/lineup.json");
  REQUIRE(scan.size() == 2);
  REQUIRE(scan.at("2.1").strength == 85);
  REQUIRE(scan.at("2.1").quality == 79);
  REQUIRE_FALSE(scan.at("2.1").live);
  REQUIRE(scan.at("5.1").quality == 91);  // only one value reported
}

TEST_CASE("fetch_live_signals reads status.json", "[signal]") {
  std::string requested;
  const auto live = tv::fetch_live_signals(
      "http://192.168.1.27", 3.0, [&](const std::string& url, double) -> json {
        requested = url;
        return json::parse(
            R"([{"Resource":"tuner0","VctNumber":"2.1","SignalStrengthPercent":88,"SignalQualityPercent":81}])");
      });
  REQUIRE(requested == "http://192.168.1.27/status.json");
  REQUIRE(live.at("2.1").strength == 88);
}

TEST_CASE("fetch_scan_signals handles a quality-only channel", "[signal]") {
  const auto scan = tv::fetch_scan_signals(
      "http://h", 5.0, [](const std::string& url, double) -> json {
        if (url == "http://h/discover.json") {
          return {{"LineupURL", "http://h/lineup.json"}};
        }
        return json::parse(
            R"([{"GuideNumber":"9.1","URL":"http://h:5004/auto/v9.1","SignalQuality":64}])");
      });
  REQUIRE(scan.at("9.1").strength == 64);
  REQUIRE(scan.at("9.1").quality == 64);
}
