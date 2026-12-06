#pragma once

// Player-facing types shared by the mpv wrapper (tv_player) and the
// controllers that drive it (tv_async), which must not depend on libmpv.

#include <optional>
#include <string>
#include <vector>

namespace tv {

struct PlayOptions {
  /** Start this many seconds into the file (virtual channels join mid-show). */
  std::optional<double> start;
  /**
   * Extra HTTP request headers ("Name: value") for this media only; reset for
   * the next play() so a server's token never reaches another host.
   */
  std::vector<std::string> headers;
  /**
   * Live TV: pause, seek, speed and frame-step are blocked (keys, mouse wheel
   * and the OSC seek bar, which is hidden) until the next play().
   */
  bool live = false;
  /**
   * Picture shown while audio-only media plays (a music channel's album
   * cover), drawn left of centre to leave room for a track panel. May carry
   * credentials, like the media URL; reset for the next play().
   */
  std::string cover_url;
};

/** What happened to the media started by play() / show_card() number `gen`. */
struct MediaEvent {
  /** Loaded: playing (any start offset applied). Ended: reached its end. */
  enum class Kind { Loaded, Ended, Failed };
  Kind kind = Kind::Loaded;
  int gen = 0;
  std::string message;  // mpv's error text for Failed
};

}  // namespace tv
