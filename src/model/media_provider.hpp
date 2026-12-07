#pragma once

// A media server that virtual channels draw from: Jellyfin (video) or
// Navidrome (music). VirtualController schedules and tunes any channel the
// same way and asks the channel's provider for its items and stream URLs.
//
// Implementations are immutable snapshots of one sign-in (replace the
// provider after signing in or out), so they can be called from worker
// threads.

#include "model/jellyfin.hpp"
#include "model/navidrome.hpp"
#include "model/virtual_channel.hpp"

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace tv {

/** Why an item failed to play. */
enum class ItemStatus { Ok, Missing, Unauthorized, Unreachable, Error };

/** A failed library request, with the server's own wording. */
class ProviderError : public std::runtime_error {
 public:
  explicit ProviderError(std::string message, bool unauthorized = false,
                         bool connectivity = false)
      : std::runtime_error(std::move(message)),
        unauthorized_(unauthorized),
        connectivity_(connectivity) {}
  bool unauthorized() const { return unauthorized_; }
  bool connectivity() const { return connectivity_; }

 private:
  bool unauthorized_;
  bool connectivity_;
};

/** What the player needs to play one item. Holds credentials: never log or save it. */
struct MediaRequest {
  std::string url;
  std::vector<std::string> headers;
  /** Picture to show while audio plays (music); empty for video. */
  std::string cover_url;
};

/** One row of the wizard's pick list. */
struct LibraryEntry {
  std::string id;      // what VirtualSource::id holds
  std::string label;   // "Seinfeld (1989)", "ABBA"
  std::string detail;  // "9 seasons · 180 episodes", "12 albums"
};

class MediaProvider {
 public:
  virtual ~MediaProvider() = default;

  virtual Provider kind() const = 0;
  /** "Jellyfin", "Navidrome". */
  virtual std::string service_name() const = 0;
  /** "Settings → Manage Connections… (Jellyfin)". */
  virtual std::string sign_in_hint() const = 0;
  virtual bool signed_in() const = 0;

  /** The kinds of source a channel can be built from, in the wizard's order. */
  virtual std::vector<SourceKind> source_kinds() const = 0;
  /** Everything of `kind` in the library. Blocking (worker thread); throws ProviderError. */
  virtual std::vector<LibraryEntry> browse(SourceKind kind) const = 0;

  /** The channel's playable items. Blocking (worker thread); throws ProviderError. */
  virtual std::vector<PoolItem> fetch_pool(const VirtualChannelDef& def) const = 0;
  /** How to play `item`. Builds URLs only; no network. */
  virtual MediaRequest media(const PoolItem& item) const = 0;
  /** Why `item_id` would not play. Blocking (worker thread); never throws. */
  virtual ItemStatus check_item(const std::string& item_id) const = 0;
};

using ProviderPtr = std::shared_ptr<const MediaProvider>;

class JellyfinProvider : public MediaProvider {
 public:
  explicit JellyfinProvider(JellyfinAuth auth, JellyfinTransport transport = {});
  Provider kind() const override { return Provider::Jellyfin; }
  std::string service_name() const override { return "Jellyfin"; }
  std::string sign_in_hint() const override;
  bool signed_in() const override { return client_.auth().signed_in(); }
  std::vector<SourceKind> source_kinds() const override;
  std::vector<LibraryEntry> browse(SourceKind kind) const override;
  std::vector<PoolItem> fetch_pool(const VirtualChannelDef& def) const override;
  MediaRequest media(const PoolItem& item) const override;
  ItemStatus check_item(const std::string& item_id) const override;
  const JellyfinAuth& auth() const { return client_.auth(); }

 private:
  JellyfinClient client_;
};

class NavidromeProvider : public MediaProvider {
 public:
  explicit NavidromeProvider(NavidromeAuth auth, NavidromeTransport transport = {});
  Provider kind() const override { return Provider::Navidrome; }
  std::string service_name() const override { return "Navidrome"; }
  std::string sign_in_hint() const override;
  bool signed_in() const override { return client_.auth().signed_in(); }
  std::vector<SourceKind> source_kinds() const override;
  std::vector<LibraryEntry> browse(SourceKind kind) const override;
  std::vector<PoolItem> fetch_pool(const VirtualChannelDef& def) const override;
  MediaRequest media(const PoolItem& item) const override;
  ItemStatus check_item(const std::string& item_id) const override;
  const NavidromeAuth& auth() const { return client_.auth(); }

 private:
  NavidromeClient client_;
};

/**
 * Resolves music sources into songs: playlists in playlist order, albums in
 * track order, artists album by album (oldest first), genres as listed.
 * Duplicates are dropped. Blocking; throws NavidromeError.
 */
/** "9 seasons · 97 episodes" (either part left out when unknown). */
std::string series_detail(const JellyfinItem& series);
/** "45 min", "2 h 5 min". */
std::string duration_text(std::int64_t seconds);

std::vector<PoolItem> build_music_pool(const VirtualChannelDef& def,
                                       const NavidromeClient& client);

}  // namespace tv
