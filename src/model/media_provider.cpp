#include "model/media_provider.hpp"

#include "infra/log.hpp"

#include <set>

namespace tv {
namespace {

constexpr const char* kJellyfinHint = "Settings \xe2\x86\x92 Manage Connections\xe2\x80\xa6 (Jellyfin)";
constexpr const char* kNavidromeHint = "Settings \xe2\x86\x92 Manage Connections\xe2\x80\xa6 (Navidrome)";

template <typename Error>
ProviderError to_provider_error(const Error& exc) {
  return ProviderError(exc.what(), exc.unauthorized(), exc.connectivity());
}

template <typename Error>
ItemStatus status_of(const Error& exc) {
  if (exc.unauthorized()) {
    return ItemStatus::Unauthorized;
  }
  return exc.connectivity() ? ItemStatus::Unreachable : ItemStatus::Error;
}

std::string plural(long long n, const char* one, const char* many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

/** Runs a client call, turning its errors into ProviderError. */
template <typename Error, typename Fn>
auto translated(Fn fn) -> decltype(fn()) {
  try {
    return fn();
  } catch (const Error& exc) {
    throw to_provider_error(exc);
  }
}

PoolItem song_item(const NavidromeSong& song) {
  PoolItem p;
  p.id = song.id;
  p.title = song.title;
  if (!song.artist.empty() && !song.album.empty()) {
    p.episode_title = song.artist + " \xc2\xb7 " + song.album;
  } else {
    p.episode_title = song.artist.empty() ? song.album : song.artist;
  }
  p.series_id = song.album_id;
  p.season = song.disc;
  p.episode = song.track;
  p.runtime = song.duration;
  p.art_id = song.cover_art.empty() ? song.album_id : song.cover_art;
  return p;
}

}  // namespace

std::string series_detail(const JellyfinItem& s) {
  std::string text;
  if (s.child_count > 0) {
    text = plural(s.child_count, "season", "seasons");
  }
  if (s.recursive_count >= 0) {
    text += (text.empty() ? "" : " \xc2\xb7 ") + plural(s.recursive_count, "episode", "episodes");
  }
  return text;
}

std::string duration_text(std::int64_t seconds) {
  const auto minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    return std::to_string(minutes) + " min";
  }
  const auto h = minutes / 60;
  const auto m = minutes % 60;
  return std::to_string(h) + " h" + (m ? " " + std::to_string(m) + " min" : "");
}

// ---- Jellyfin -------------------------------------------------------------------

JellyfinProvider::JellyfinProvider(JellyfinAuth auth, JellyfinTransport transport)
    : client_(std::move(auth), std::move(transport)) {}

std::string JellyfinProvider::sign_in_hint() const { return kJellyfinHint; }

std::vector<SourceKind> JellyfinProvider::source_kinds() const {
  return {SourceKind::Series, SourceKind::Movie, SourceKind::Genre, SourceKind::Collection};
}

std::vector<LibraryEntry> JellyfinProvider::browse(SourceKind kind) const {
  return translated<JellyfinError>([&] {
    std::vector<LibraryEntry> out;
    switch (kind) {
      case SourceKind::Genre:
        for (const auto& name : client_.movie_genres()) {
          out.push_back({name, name, ""});
        }
        break;
      case SourceKind::Series:
        for (const auto& s : client_.series()) {
          out.push_back({s.id, s.display_title(), series_detail(s)});
        }
        break;
      case SourceKind::Movie:
        for (const auto& m : client_.movies()) {
          out.push_back(
              {m.id, m.display_title(), m.runtime > 0 ? duration_text(m.runtime) : std::string()});
        }
        break;
      case SourceKind::Collection:
        for (const auto& c : client_.collections()) {
          std::string detail = c.type == "Playlist" ? "Playlist" : "Collection";
          if (c.child_count > 0) {
            detail += " \xc2\xb7 " + plural(c.child_count, "item", "items");
          }
          out.push_back({c.id, c.name, detail});
        }
        break;
      case SourceKind::Artist:
      case SourceKind::Album:
      case SourceKind::Playlist:
        break;
    }
    return out;
  });
}

std::vector<PoolItem> JellyfinProvider::fetch_pool(const VirtualChannelDef& def) const {
  try {
    return build_pool(def, client_);
  } catch (const JellyfinError& exc) {
    throw to_provider_error(exc);
  }
}

MediaRequest JellyfinProvider::media(const PoolItem& item) const {
  return MediaRequest{client_.stream_url(item.id), client_.stream_headers(), {}};
}

ItemStatus JellyfinProvider::check_item(const std::string& item_id) const {
  try {
    return client_.items_by_id({item_id}).empty() ? ItemStatus::Missing : ItemStatus::Ok;
  } catch (const JellyfinError& exc) {
    return status_of(exc);
  } catch (const std::exception&) {
    return ItemStatus::Error;
  }
}

// ---- Navidrome ------------------------------------------------------------------

NavidromeProvider::NavidromeProvider(NavidromeAuth auth, NavidromeTransport transport)
    : client_(std::move(auth), std::move(transport)) {}

std::string NavidromeProvider::sign_in_hint() const { return kNavidromeHint; }

std::vector<SourceKind> NavidromeProvider::source_kinds() const {
  return {SourceKind::Playlist, SourceKind::Artist, SourceKind::Album, SourceKind::Genre};
}

std::vector<LibraryEntry> NavidromeProvider::browse(SourceKind kind) const {
  return translated<NavidromeError>([&] {
    std::vector<LibraryEntry> out;
    auto songs = [](const NavidromeEntry& e) {
      return e.song_count >= 0 ? plural(e.song_count, "song", "songs") : std::string();
    };
    switch (kind) {
      case SourceKind::Playlist:
        for (const auto& p : client_.playlists()) {
          std::string detail = songs(p);
          if (p.duration > 0) {
            detail += (detail.empty() ? "" : " \xc2\xb7 ") + duration_text(p.duration);
          }
          out.push_back({p.id, p.name, detail});
        }
        break;
      case SourceKind::Artist:
        for (const auto& a : client_.artists()) {
          out.push_back({a.id, a.name,
                         a.album_count >= 0 ? plural(a.album_count, "album", "albums")
                                            : std::string()});
        }
        break;
      case SourceKind::Album:
        for (const auto& a : client_.albums()) {
          std::string label = a.name;
          if (!a.artist.empty()) {
            label += " \xe2\x80\x94 " + a.artist;
          }
          std::string detail = a.year > 0 ? std::to_string(a.year) : std::string();
          if (!songs(a).empty()) {
            detail += (detail.empty() ? "" : " \xc2\xb7 ") + songs(a);
          }
          out.push_back({a.id, label, detail});
        }
        break;
      case SourceKind::Genre:
        for (const auto& g : client_.genres()) {
          out.push_back({g.id, g.name, songs(g)});
        }
        break;
      case SourceKind::Series:
      case SourceKind::Movie:
      case SourceKind::Collection:
        break;
    }
    return out;
  });
}

std::vector<PoolItem> NavidromeProvider::fetch_pool(const VirtualChannelDef& def) const {
  try {
    return build_music_pool(def, client_);
  } catch (const NavidromeError& exc) {
    throw to_provider_error(exc);
  }
}

MediaRequest NavidromeProvider::media(const PoolItem& item) const {
  return MediaRequest{client_.stream_url(item.id), {}, client_.cover_url(item.art_id)};
}

ItemStatus NavidromeProvider::check_item(const std::string& item_id) const {
  try {
    client_.song(item_id);
    return ItemStatus::Ok;
  } catch (const NavidromeError& exc) {
    if (!exc.unauthorized() && !exc.connectivity()) {
      return ItemStatus::Missing;  // getSong failed for this id only
    }
    return status_of(exc);
  } catch (const std::exception&) {
    return ItemStatus::Error;
  }
}

std::vector<PoolItem> build_music_pool(const VirtualChannelDef& def,
                                       const NavidromeClient& client) {
  std::vector<PoolItem> pool;
  std::set<std::string> seen;
  auto add_all = [&](const std::vector<NavidromeSong>& songs) {
    for (const auto& song : songs) {
      if (seen.insert(song.id).second) {
        pool.push_back(song_item(song));
      }
    }
  };
  for (const auto& source : def.sources) {
    switch (source.kind) {
      case SourceKind::Playlist:
        add_all(client.playlist_songs(source.id));
        break;
      case SourceKind::Album:
        add_all(client.album_songs(source.id));
        break;
      case SourceKind::Artist:
        add_all(client.artist_songs(source.id));
        break;
      case SourceKind::Genre:
        add_all(client.genre_songs(source.id));
        break;
      case SourceKind::Series:
      case SourceKind::Movie:
      case SourceKind::Collection:
        TV_LOG_WARN(log::kNavidrome, "Ignoring video source '{}' on music channel '{}'",
                    source.label, def.name);
        break;
    }
  }
  TV_LOG_INFO(log::kNavidrome, "Channel '{}': {} song(s) from {} source(s)", def.name,
              pool.size(), def.sources.size());
  return pool;
}

}  // namespace tv
