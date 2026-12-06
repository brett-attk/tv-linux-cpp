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

TEST_CASE("track cards show the song, its progress and what plays next", "[virtual][card][music]") {
  tv::TrackCard card;
  card.title = "Take Five";
  card.subtitle = "Dave Brubeck \xc2\xb7 Time Out";
  card.elapsed = 65;
  card.duration = 324;
  card.up_next = {{"So What", "Miles Davis \xc2\xb7 Kind of Blue"},
                  {"Blue in Green", ""},
                  {"Naima", "John Coltrane"},
                  {"Not shown", ""}};
  card.channel_name = "Jazz {Radio}";
  const auto text = tv::render_track_card(card);
  REQUIRE(text.find("NOW PLAYING") != std::string::npos);
  REQUIRE(text.find("Take Five") != std::string::npos);
  REQUIRE(text.find("Dave Brubeck \xc2\xb7 Time Out") != std::string::npos);
  REQUIRE(text.find("1:05") != std::string::npos);  // elapsed
  REQUIRE(text.find("5:24") != std::string::npos);  // length
  REQUIRE(text.find("UP NEXT") != std::string::npos);
  REQUIRE(text.find("So What \xe2\x80\x94 Miles Davis") != std::string::npos);
  REQUIRE(text.find("Naima") != std::string::npos);
  REQUIRE(text.find("Not shown") == std::string::npos);  // three at most
  REQUIRE(text.find("Jazz (Radio)") != std::string::npos);  // escaped

  // The bar: a track and a filled part (65/324 of its width).
  std::size_t shapes = 0;
  for (auto at = text.find("\\p1"); at != std::string::npos; at = text.find("\\p1", at + 1)) {
    ++shapes;
  }
  REQUIRE(shapes == 3);  // panel, bar, filled part

  card.elapsed = 0;
  card.up_next.clear();
  const auto start = tv::render_track_card(card);
  REQUIRE(start.find("UP NEXT") == std::string::npos);
  std::size_t start_shapes = 0;
  for (auto at = start.find("\\p1"); at != std::string::npos; at = start.find("\\p1", at + 1)) {
    ++start_shapes;
  }
  REQUIRE(start_shapes == 2);  // nothing filled yet
}

TEST_CASE("ellipsize cuts on character boundaries", "[virtual][card]") {
  REQUIRE(tv::ellipsize("short", 10) == "short");
  REQUIRE(tv::ellipsize("exactly10!", 10) == "exactly10!");
  REQUIRE(tv::ellipsize("abcdefghijk", 5) == "abcd\xe2\x80\xa6");
  // "Café Tacvba" with a two-byte é: never split inside it.
  REQUIRE(tv::ellipsize("Caf\xc3\xa9 Tacvba", 4) == "Caf\xe2\x80\xa6");
  REQUIRE(tv::ellipsize("Caf\xc3\xa9 Tacvba", 5) == "Caf\xc3\xa9\xe2\x80\xa6");
}
