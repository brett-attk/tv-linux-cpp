#include "presenter/virtual_card.hpp"

#include <catch2/catch_test_macros.hpp>

using tv::CardInfo;

TEST_CASE("cards show the next program, the channel and a countdown", "[virtual][card]") {
  CardInfo card;
  card.headline = "Coming up next";
  card.next = CardInfo::Next{"Seinfeld", "S4E11 · The Contest", 0};
  card.channel_name = "Sitcoms";
  card.remaining = 245;
  const auto text = tv::render_card(card);
  REQUIRE(text.find("\\p1") != std::string::npos);  // the panel is drawn first
  REQUIRE(text.find("COMING UP NEXT") != std::string::npos);
  REQUIRE(text.find("Seinfeld") != std::string::npos);
  REQUIRE(text.find("S4E11 · The Contest") != std::string::npos);
  REQUIRE(text.find("Sitcoms") != std::string::npos);
  REQUIRE(text.find("4:05") != std::string::npos);
  REQUIRE(text.find("\\fs56") != std::string::npos);  // a short title at full size
}

TEST_CASE("cards escape text and fit long titles", "[virtual][card]") {
  CardInfo card;
  card.headline = "Please stand by";
  card.detail = "Bad {\\an1} name\nhere";
  card.channel_name = "{\\fs99}";
  const auto text = tv::render_card(card);
  REQUIRE(text.find("Bad (/an1) name here") != std::string::npos);
  REQUIRE(text.find("{\\fs99}") == std::string::npos);
  REQUIRE(text.find("(/fs99)") != std::string::npos);
  REQUIRE(text.find(":0") == std::string::npos);  // no countdown without `remaining`

  card.next = CardInfo::Next{std::string(80, 'T'), "", 0};
  const auto long_title = tv::render_card(card);
  REQUIRE(long_title.find("\\fs30\\b1") != std::string::npos);  // shrunk to the minimum
  REQUIRE(long_title.find("Bad (") == std::string::npos);       // detail yields to `next`
}

TEST_CASE("countdowns never go negative", "[virtual][card]") {
  REQUIRE(tv::format_countdown(0) == "0:00");
  REQUIRE(tv::format_countdown(59) == "0:59");
  REQUIRE(tv::format_countdown(600) == "10:00");
  REQUIRE(tv::format_countdown(-5) == "0:00");
}
