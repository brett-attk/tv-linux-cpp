#include "model/hdhr_guide.hpp"

#include "infra/log.hpp"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <fstream>
#include <memory>
#include <system_error>

#include <sys/stat.h>

#include <curl/curl.h>

namespace tv {
namespace {

constexpr std::size_t kMaxSynopsis = 400;

bool is_guide_number(const std::string& s) {
  if (s.empty() || !std::isdigit(static_cast<unsigned char>(s.front())) ||
      !std::isdigit(static_cast<unsigned char>(s.back()))) {
    return false;
  }
  return std::all_of(s.begin(), s.end(), [](char c) {
    return std::isdigit(static_cast<unsigned char>(c)) || c == '.';
  });
}

std::string url_escape(const std::string& value) {
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(),
                                                           &curl_easy_cleanup);
  if (!curl) {
    throw HdhrError("Could not initialise the HTTP client.");
  }
  char* escaped =
      curl_easy_escape(curl.get(), value.data(), static_cast<int>(value.size()));
  if (!escaped) {
    throw HdhrError("Could not encode the guide request.");
  }
  std::string out(escaped);
  curl_free(escaped);
  return out;
}

std::string string_field(const nlohmann::json& obj, const char* key) {
  const auto it = obj.find(key);
  return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::optional<std::int64_t> time_field(const nlohmann::json& obj, const char* key) {
  const auto it = obj.find(key);
  if (it == obj.end() || !it->is_number()) {
    return std::nullopt;
  }
  return it->get<std::int64_t>();
}

}  // namespace

std::optional<HdhrStreamRef> parse_stream_url(const std::string& url) {
  const auto scheme_end = url.find("://");
  if (scheme_end == std::string::npos) {
    return std::nullopt;
  }
  std::string scheme = url.substr(0, scheme_end);
  std::transform(scheme.begin(), scheme.end(), scheme.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (scheme != "http") {
    return std::nullopt;
  }
  const auto host_start = scheme_end + 3;
  const auto path_start = url.find('/', host_start);
  if (path_start == std::string::npos) {
    return std::nullopt;
  }
  std::string host = url.substr(host_start, path_start - host_start);
  if (host.empty() || host.find('@') != std::string::npos) {
    return std::nullopt;
  }
  // Drop the port: streams use 5004, the guide API needs the web port (80).
  if (host.front() != '[') {
    if (const auto colon = host.rfind(':'); colon != std::string::npos) {
      host.erase(colon);
    }
  } else if (const auto bracket = host.find(']'); bracket != std::string::npos) {
    host.erase(bracket + 1);
  }

  std::string path = url.substr(path_start);
  if (const auto q = path.find_first_of("?#"); q != std::string::npos) {
    path.erase(q);
  }
  // "/auto/v2.1" or "/tuner0/v2.1"
  const auto second = path.find('/', 1);
  if (second == std::string::npos) {
    return std::nullopt;
  }
  const std::string first = path.substr(1, second - 1);
  const bool tuner_dir =
      first == "auto" ||
      (first.size() > 5 && first.compare(0, 5, "tuner") == 0 &&
       std::all_of(first.begin() + 5, first.end(),
                   [](unsigned char c) { return std::isdigit(c); }));
  const std::string leaf = path.substr(second + 1);
  if (!tuner_dir || leaf.size() < 2 || leaf.front() != 'v') {
    return std::nullopt;
  }
  const std::string number = leaf.substr(1);
  if (!is_guide_number(number)) {
    return std::nullopt;
  }
  return HdhrStreamRef{"http://" + host, number};
}

GuideByNumber parse_guide(const nlohmann::json& payload) {
  if (!payload.is_array()) {
    throw HdhrError("The TV guide service returned an unexpected response.");
  }
  GuideByNumber guide;
  for (const auto& channel : payload) {
    if (!channel.is_object()) {
      continue;
    }
    const std::string number = string_field(channel, "GuideNumber");
    const auto programs = channel.find("Guide");
    if (number.empty() || programs == channel.end() || !programs->is_array()) {
      continue;
    }
    auto& list = guide[number];
    for (const auto& item : *programs) {
      if (!item.is_object()) {
        continue;
      }
      const auto start = time_field(item, "StartTime");
      const auto end = time_field(item, "EndTime");
      GuideProgram program;
      program.title = string_field(item, "Title");
      if (!start || !end || *end <= *start || program.title.empty()) {
        continue;
      }
      program.start = *start;
      program.end = *end;
      program.episode_title = string_field(item, "EpisodeTitle");
      program.synopsis = string_field(item, "Synopsis");
      if (program.synopsis.size() > kMaxSynopsis) {
        program.synopsis.resize(kMaxSynopsis);
        program.synopsis += "…";
      }
      list.push_back(std::move(program));
    }
    std::sort(list.begin(), list.end(),
              [](const GuideProgram& a, const GuideProgram& b) {
                return a.start < b.start;
              });
    if (list.empty()) {
      guide.erase(number);
    }
  }
  return guide;
}

GuideByNumber fetch_guide(const std::string& device_base, double timeout,
                          const JsonGetter& getter_arg) {
  const JsonGetter getter =
      getter_arg ? getter_arg
                 : JsonGetter([](const std::string& url, double t) {
                     return http_get_json(url, t);
                   });
  const nlohmann::json info = getter(device_base + "/discover.json", timeout);
  const std::string auth = info.is_object() ? string_field(info, "DeviceAuth") : "";
  if (auth.empty()) {
    throw HdhrError("The HDHomeRun did not provide a guide authorisation code.",
                    false, device_base);
  }
  const auto guide = parse_guide(getter(
      std::string(kHdhrGuideUrl) + "?DeviceAuth=" + url_escape(auth), timeout));
  TV_LOG_INFO(log::kHdhr, "Loaded TV guide for {} channel(s) from {}", guide.size(),
              device_base);
  return guide;
}

std::int64_t coverage_end(const GuideByNumber& guide) {
  std::int64_t end = 0;
  bool first = true;
  for (const auto& [number, programs] : guide) {
    if (programs.empty()) {
      continue;
    }
    const std::int64_t last = programs.back().end;
    end = first ? last : std::min(end, last);
    first = false;
  }
  return end;
}

bool guide_is_current(const GuideByNumber& guide, std::int64_t now) {
  if (guide.empty()) {
    return false;
  }
  std::int64_t earliest_start = 0;
  bool first = true;
  for (const auto& [number, programs] : guide) {
    if (!programs.empty()) {
      earliest_start = first ? programs.front().start
                             : std::min(earliest_start, programs.front().start);
      first = false;
    }
  }
  // Outside the saved episode times (clock moved back, or listings run out).
  return !first && now >= earliest_start &&
         now < coverage_end(guide) - kGuideRefreshMargin;
}

void prune_guide(GuideByNumber& guide, std::int64_t now) {
  for (auto it = guide.begin(); it != guide.end();) {
    auto& programs = it->second;
    programs.erase(std::remove_if(programs.begin(), programs.end(),
                                  [now](const GuideProgram& p) { return p.end <= now; }),
                   programs.end());
    it = programs.empty() ? guide.erase(it) : std::next(it);
  }
}

GuideByDevice load_guide_cache(const std::filesystem::path& path) {
  GuideByDevice out;
  std::ifstream in(path);
  if (!in) {
    return out;
  }
  try {
    nlohmann::json data;
    in >> data;
    if (!data.is_object() || data.value("version", 0) != 1 || !data.contains("devices") ||
        !data["devices"].is_object()) {
      TV_LOG_WARN(log::kHdhr, "Ignoring unrecognised guide cache {}", path.string());
      return out;
    }
    for (const auto& [device, channels] : data["devices"].items()) {
      if (!channels.is_object()) {
        continue;
      }
      GuideByNumber guide;
      for (const auto& [number, programs] : channels.items()) {
        if (!programs.is_array()) {
          continue;
        }
        auto& list = guide[number];
        for (const auto& p : programs) {
          if (!p.is_object()) {
            continue;
          }
          const auto start = time_field(p, "start");
          const auto end = time_field(p, "end");
          GuideProgram program;
          program.title = string_field(p, "title");
          if (!start || !end || *end <= *start || program.title.empty()) {
            continue;
          }
          program.start = *start;
          program.end = *end;
          program.episode_title = string_field(p, "episode");
          program.synopsis = string_field(p, "synopsis");
          list.push_back(std::move(program));
        }
        std::sort(list.begin(), list.end(),
                  [](const GuideProgram& a, const GuideProgram& b) {
                    return a.start < b.start;
                  });
        if (list.empty()) {
          guide.erase(number);
        }
      }
      if (!guide.empty()) {
        out[device] = std::move(guide);
      }
    }
  } catch (const std::exception& exc) {
    TV_LOG_WARN(log::kHdhr, "Ignoring unreadable guide cache {}: {}", path.string(),
                exc.what());
    out.clear();
  }
  return out;
}

void save_guide_cache(const std::filesystem::path& path, const GuideByDevice& guides) {
  nlohmann::json devices = nlohmann::json::object();
  for (const auto& [device, guide] : guides) {
    nlohmann::json channels = nlohmann::json::object();
    for (const auto& [number, programs] : guide) {
      nlohmann::json list = nlohmann::json::array();
      for (const auto& p : programs) {
        nlohmann::json item{{"start", p.start}, {"end", p.end}, {"title", p.title}};
        if (!p.episode_title.empty()) {
          item["episode"] = p.episode_title;
        }
        if (!p.synopsis.empty()) {
          item["synopsis"] = p.synopsis;
        }
        list.push_back(std::move(item));
      }
      channels[number] = std::move(list);
    }
    devices[device] = std::move(channels);
  }
  const nlohmann::json data{{"version", 1}, {"devices", std::move(devices)}};

  std::filesystem::create_directories(path.parent_path());
  const auto tmp = std::filesystem::path(path.string() + ".tmp");
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) {
      throw std::system_error(errno, std::generic_category(),
                              "Failed to write guide cache");
    }
    ::chmod(tmp.c_str(), 0600);
    out << data.dump() << '\n';
    if (!out) {
      throw std::system_error(errno, std::generic_category(),
                              "Failed to write guide cache");
    }
  }
  std::filesystem::rename(tmp, path);
}

NowNext now_next(const std::vector<GuideProgram>& programs, std::int64_t now) {
  NowNext out;
  for (const auto& program : programs) {
    if (program.end <= now) {
      continue;
    }
    if (program.start <= now && !out.now) {
      out.now = program;
      continue;
    }
    if (program.start > now) {
      out.next = program;
      break;
    }
  }
  return out;
}

std::string format_clock(std::int64_t unix_seconds) {
  const std::time_t t = static_cast<std::time_t>(unix_seconds);
  std::tm local{};
  localtime_r(&t, &local);
  char buf[32];
  // "%I" pads the hour ("08:00 PM"); drop the zero ("%-I" is a glibc extension).
  if (std::strftime(buf, sizeof(buf), "%I:%M %p", &local) == 0) {
    return {};
  }
  return buf[0] == '0' ? std::string(buf + 1) : std::string(buf);
}

std::string format_now_line(const NowNext& info) {
  if (info.now) {
    return info.now->title + " · until " + format_clock(info.now->end);
  }
  if (info.next) {
    return "Next: " + info.next->title + " at " + format_clock(info.next->start);
  }
  return {};
}

std::string format_guide_tooltip(const NowNext& info) {
  std::string out;
  if (info.now) {
    const auto& p = *info.now;
    out += "Now: " + p.title + " (" + format_clock(p.start) + "–" +
           format_clock(p.end) + ")";
    if (!p.episode_title.empty()) {
      out += "\n" + p.episode_title;
    }
    if (!p.synopsis.empty()) {
      out += "\n" + p.synopsis;
    }
  }
  if (info.next) {
    if (!out.empty()) {
      out += "\n\n";
    }
    out += "Next: " + info.next->title + " at " + format_clock(info.next->start);
    if (!info.next->episode_title.empty()) {
      out += " — " + info.next->episode_title;
    }
  }
  return out;
}

}  // namespace tv
