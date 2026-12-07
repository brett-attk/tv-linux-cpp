#include "presenter/guide_controller.hpp"

#include "infra/log.hpp"
#include "infra/paths.hpp"

#include <ctime>

#include <glibmm/main.h>

namespace tv {

GuideController::Deps GuideController::default_deps() {
  Deps deps;
  deps.fetch = [](const std::string& device) { return fetch_guide(device); };
  deps.cache_file = Paths::guide_cache_file();
  deps.clock = [] { return static_cast<std::int64_t>(std::time(nullptr)); };
  return deps;
}

GuideController::GuideController(Deps deps, bool enabled)
    : deps_(std::move(deps)), enabled_(enabled) {
  if (!deps_.clock) {
    deps_.clock = [] { return static_cast<std::int64_t>(std::time(nullptr)); };
  }
  if (!enabled_) {
    TV_LOG_INFO(log::kHdhr, "TV guide disabled in settings");
    return;
  }
  // Saved listings are read in the background. Until they arrive this counts
  // as a download in progress, so refresh() waits rather than fetching what
  // the cache may already hold.
  if (!deps_.cache_file.empty()) {
    fetching_ = true;
    bg::run("guide-cache", [life = life_, file = deps_.cache_file, this] {
      auto guides = load_guide_cache(file);
      bg::post(life, [this, guides = std::move(guides)]() mutable {
        on_cache_loaded(std::move(guides));
      });
    });
  }
  tick_ = Glib::signal_timeout().connect(
      [this] {
        refresh();  // no-op while the saved listings still cover now
        apply();
        return true;
      },
      static_cast<unsigned int>(deps_.tick.count()));
}

GuideController::~GuideController() {
  life_->end();  // in-flight downloads finish in the background, unseen
  tick_.disconnect();
}

std::set<std::string> GuideController::devices() const {
  std::set<std::string> out;
  for (const auto& channel : channels_) {
    auto ref = parse_stream_url(channel.url);
    if (!ref || out.count(ref->device_base)) {
      continue;
    }
    if (deps_.may_share_device && !deps_.may_share_device(ref->device_base)) {
      if (told_no_consent_.insert(ref->device_base).second) {
        TV_LOG_INFO(log::kHdhr,
                    "Not downloading the TV guide for {}: sharing its device ID "
                    "was not allowed",
                    ref->device_base);
      }
      continue;
    }
    told_no_consent_.erase(ref->device_base);
    out.insert(ref->device_base);
  }
  return out;
}

std::set<std::string> GuideController::stale_devices(std::int64_t now) const {
  std::set<std::string> out;
  for (const auto& device : devices()) {
    const auto guide = guides_.find(device);
    if (guide != guides_.end() && guide_is_current(guide->second, now)) {
      continue;
    }
    const auto attempt = last_attempt_.find(device);
    if (attempt != last_attempt_.end() && now >= attempt->second &&
        now - attempt->second < deps_.retry_seconds) {
      continue;  // tried recently
    }
    out.insert(device);
  }
  return out;
}

void GuideController::set_channels(std::vector<Channel> channels) {
  channels_ = std::move(channels);
  refresh();
  apply();
}

void GuideController::set_playing(const std::optional<Channel>& channel) {
  playing_ = channel;
  apply();
}

void GuideController::refresh_now() {
  if (!enabled_) {
    TV_LOG_INFO(log::kHdhr, "TV guide is disabled in settings; not refreshing");
    return;
  }
  refresh(true);
}

void GuideController::consent_changed() {
  if (!enabled_) {
    return;
  }
  // A device just allowed should not wait out a retry from before.
  last_attempt_.clear();
  refresh();
  apply();
}

void GuideController::refresh(bool force) {
  if (!enabled_ || !deps_.fetch) {
    return;
  }
  if (fetching_) {
    refetch_after_ = true;  // check again once this download finishes
    force_after_ = force_after_ || force;
    return;
  }
  const std::int64_t now = deps_.clock();
  auto targets = force ? devices() : stale_devices(now);
  if (targets.empty()) {
    return;
  }
  for (const auto& device : targets) {
    last_attempt_[device] = now;
  }
  TV_LOG_DEBUG(log::kHdhr, "Downloading TV guide for {} device(s){}", targets.size(),
               force ? " (requested)" : "");
  fetching_ = true;
  // The worker only touches its own copies; results come back via post().
  bg::run("guide-fetch", [life = life_, fetch = deps_.fetch, targets, this] {
    GuideByDevice guides;
    for (const auto& device : targets) {
      try {
        guides[device] = fetch(device);
      } catch (const std::exception& exc) {
        TV_LOG_WARN(log::kHdhr, "Could not load TV guide for {}: {}", device,
                    exc.what());
      }
    }
    bg::post(life, [this, guides = std::move(guides)]() mutable {
      on_fetched(std::move(guides));
    });
  });
}

void GuideController::on_cache_loaded(GuideByDevice guides) {
  if (!guides.empty()) {
    TV_LOG_INFO(log::kHdhr, "Loaded saved TV guide for {} device(s)", guides.size());
  }
  const std::int64_t now = deps_.clock();
  for (auto& [device, guide] : guides) {
    prune_guide(guide, now);
    guides_.emplace(device, std::move(guide));
  }
  fetching_ = false;
  apply();
  const bool force = force_after_;
  refetch_after_ = false;
  force_after_ = false;
  refresh(force);  // devices the saved listings no longer cover
}

void GuideController::on_fetched(GuideByDevice guides) {
  fetching_ = false;
  const std::int64_t now = deps_.clock();
  for (auto& [device, guide] : guides) {
    prune_guide(guide, now);
    guides_[device] = std::move(guide);  // failed devices keep old listings
    const auto end = coverage_end(guides_[device]);
    TV_LOG_DEBUG(log::kHdhr, "TV guide for {} covers the next {} min", device,
                 end > now ? (end - now) / 60 : 0);
  }
  if (!guides.empty()) {
    save_cache();
  }
  apply();
  if (refetch_after_) {
    const bool force = force_after_;
    refetch_after_ = false;
    force_after_ = false;
    refresh(force);
  }
}

void GuideController::save_cache() {
  if (deps_.cache_file.empty()) {
    return;
  }
  // A snapshot, written off the UI thread (disk can be slow: network homes);
  // the newest of several queued saves wins. Failures are only logged: the
  // cache is refilled by the next download.
  writer_.write("guide", "the TV guide cache",
                [file = deps_.cache_file, snapshot = guides_] { save_guide_cache(file, snapshot); });
}

NowNext GuideController::lookup(const std::string& url, std::int64_t now) const {
  const auto ref = parse_stream_url(url);
  if (!ref) {
    return {};
  }
  const auto device = guides_.find(ref->device_base);
  if (device == guides_.end()) {
    return {};
  }
  const auto programs = device->second.find(ref->guide_number);
  if (programs == device->second.end()) {
    return {};
  }
  return now_next(programs->second, now);
}

std::vector<GuideProgram> GuideController::programs(const std::string& url,
                                                    std::int64_t from,
                                                    std::int64_t to) const {
  std::vector<GuideProgram> out;
  const auto ref = parse_stream_url(url);
  if (!ref) {
    return out;
  }
  const auto device = guides_.find(ref->device_base);
  if (device == guides_.end()) {
    return out;
  }
  const auto list = device->second.find(ref->guide_number);
  if (list == device->second.end()) {
    return out;
  }
  for (const auto& program : list->second) {
    if (program.end > from && program.start < to) {
      out.push_back(program);
    }
  }
  return out;
}

void GuideController::apply() {
  const std::int64_t now = deps_.clock();
  if (deps_.show_channel) {
    for (const auto& channel : channels_) {
      const NowNext info = lookup(channel.url, now);
      deps_.show_channel(channel.id, format_now_line(info),
                         format_guide_tooltip(info));
    }
  }
  if (deps_.show_playing) {
    deps_.show_playing(playing_ ? format_guide_tooltip(lookup(playing_->url, now))
                                : std::string());
  }
}

}  // namespace tv
