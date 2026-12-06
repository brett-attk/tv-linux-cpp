#include "model/hdhomerun.hpp"

#include "infra/log.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <memory>
#include <sstream>

#include <curl/curl.h>

namespace tv {
namespace {

std::string trim_copy(std::string s) {
  auto not_space = [](unsigned char c) { return !std::isspace(c); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
  return s;
}

std::string to_lower(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return s;
}

struct UrlParts {
  std::string scheme;
  std::string netloc;
  std::string hostname;
  std::string path;
};

bool parse_url(const std::string& url, UrlParts& out) {
  // Minimal parser: scheme://netloc/path
  const auto scheme_end = url.find("://");
  if (scheme_end == std::string::npos) {
    return false;
  }
  out.scheme = to_lower(url.substr(0, scheme_end));
  const size_t auth_start = scheme_end + 3;
  if (auth_start >= url.size()) {
    return false;
  }
  size_t path_start = url.find('/', auth_start);
  if (path_start == std::string::npos) {
    out.netloc = url.substr(auth_start);
    out.path.clear();
  } else {
    out.netloc = url.substr(auth_start, path_start - auth_start);
    out.path = url.substr(path_start);
  }
  if (out.netloc.empty()) {
    return false;
  }
  // hostname without userinfo/port
  std::string host = out.netloc;
  const auto at = host.rfind('@');
  if (at != std::string::npos) {
    host = host.substr(at + 1);
  }
  if (!host.empty() && host.front() == '[') {
    const auto bracket = host.find(']');
    out.hostname = bracket == std::string::npos ? host : host.substr(1, bracket - 1);
  } else {
    const auto colon = host.rfind(':');
    out.hostname = colon == std::string::npos ? host : host.substr(0, colon);
  }
  return !out.hostname.empty();
}

std::string join_url(const UrlParts& parts) {
  return parts.scheme + "://" + parts.netloc + parts.path;
}

std::string rstrip_slash(std::string s) {
  while (!s.empty() && s.back() == '/') {
    s.pop_back();
  }
  return s;
}

bool ends_with(const std::string& value, const std::string& suffix) {
  return value.size() >= suffix.size() &&
         value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

struct Body {
  std::string text;
  size_t max_bytes = kHdhrMaxResponseBytes;
};

size_t curl_write(char* ptr, size_t size, size_t nmemb, void* userdata) {
  auto* out = static_cast<Body*>(userdata);
  const size_t total = size * nmemb;
  if (out->text.size() + total > out->max_bytes + 1) {
    out->text.append(ptr, std::min(total, out->max_bytes + 1 - out->text.size()));
    return 0;  // abort
  }
  out->text.append(ptr, total);
  return total;
}

/** CURLOPT_DEBUGFUNCTION: libcurl's verbose output (no bodies) at TRACE. */
int curl_trace(CURL*, curl_infotype type, char* data, size_t size, void*) {
  const char* tag = nullptr;
  switch (type) {
    case CURLINFO_TEXT:
      tag = "*";
      break;
    case CURLINFO_HEADER_IN:
      tag = "<";
      break;
    case CURLINFO_HEADER_OUT:
      tag = ">";
      break;
    default:
      return 0;  // skip bodies and TLS data
  }
  std::string_view text(data, size);
  while (!text.empty()) {
    const auto eol = text.find('\n');
    std::string_view line = text.substr(0, eol);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    if (!line.empty()) {
      TV_LOG_TRACE(log::kNet, "{} {}", tag, line);
    }
    if (eol == std::string_view::npos) {
      break;
    }
    text.remove_prefix(eol + 1);
  }
  return 0;
}

[[noreturn]] void raise_connectivity(const std::string& message,
                                     const std::string& url) {
  TV_LOG_ERROR(log::kNet, "{} ({})", message, url);
  throw HdhrError(message, true, url);
}

std::vector<std::string> parse_tags(const nlohmann::json& raw) {
  std::vector<std::string> tags;
  if (raw.is_null()) {
    return tags;
  }
  if (raw.is_array()) {
    for (const auto& item : raw) {
      const std::string text = trim_copy(item.is_string() ? item.get<std::string>()
                                                          : item.dump());
      if (!text.empty()) {
        tags.push_back(text);
      }
    }
    return tags;
  }
  std::string text = trim_copy(raw.is_string() ? raw.get<std::string>() : raw.dump());
  if (text.empty()) {
    return tags;
  }
  std::stringstream ss(text);
  std::string part;
  while (std::getline(ss, part, ',')) {
    part = trim_copy(part);
    if (!part.empty()) {
      tags.push_back(part);
    }
  }
  return tags;
}

std::optional<int> percent_field(const nlohmann::json& item, const char* key) {
  const auto it = item.find(key);
  if (it == item.end() || !it->is_number()) {
    return std::nullopt;
  }
  return std::clamp(it->get<int>(), 0, 100);
}

JsonGetter default_getter() {
  return [](const std::string& url, double timeout) {
    return http_get_json(url, timeout);
  };
}

}  // namespace

HdhrError::HdhrError(std::string message, bool connectivity,
                     std::optional<std::string> url, int http_status)
    : std::runtime_error(std::move(message)),
      connectivity_(connectivity),
      url_(std::move(url)),
      http_status_(http_status) {}

const HttpService& hdhr_http_service() {
  static const HttpService service{
      "HDHomeRun",
      "the HDHomeRun",
      "the HDHomeRun device",
      "Is the device powered on?",
      "Check the device address.",
      "The device may be busy or scanning channels.",
  };
  return service;
}

bool HdhrChannel::has_drm() const {
  for (const auto& tag : tags) {
    if (to_lower(tag) == "drm") {
      return true;
    }
  }
  return false;
}

std::string HdhrChannel::display_name() const {
  const std::string number = trim_copy(guide_number);
  const std::string name = trim_copy(guide_name);
  std::string label;
  if (!number.empty() && !name.empty()) {
    label = number + "  " + name;
  } else if (!number.empty()) {
    label = number;
  } else if (!name.empty()) {
    label = name;
  } else {
    label = url;
  }
  if (has_drm()) {
    label += "  (DRM)";
  }
  return label;
}

std::string normalize_device_url(const std::string& user_input) {
  std::string text = trim_copy(user_input);
  if (text.empty()) {
    throw HdhrError("Enter an HDHomeRun device URL or IP address.");
  }
  if (text.find("://") == std::string::npos) {
    text = "http://" + text;
  }
  UrlParts parts;
  if (!parse_url(text, parts) ||
      (parts.scheme != "http" && parts.scheme != "https")) {
    throw HdhrError("Enter a valid http:// URL or IP address.");
  }
  std::string path = parts.path;
  while (!path.empty() && path.back() == '/') {
    path.pop_back();
  }
  if (ends_with(path, "/lineup.json") || ends_with(path, "/discover.json")) {
    const auto slash = path.rfind('/');
    path = slash == std::string::npos ? std::string() : path.substr(0, slash);
  }
  parts.path = path;
  return rstrip_slash(join_url(parts));
}

std::string validate_fetch_url(const std::string& url,
                               const std::optional<std::string>& allowed_hostname) {
  const std::string text = trim_copy(url);
  UrlParts parts;
  if (!parse_url(text, parts) ||
      (parts.scheme != "http" && parts.scheme != "https") || parts.netloc.empty()) {
    throw HdhrError(
        "Refusing to fetch a non-http(s) URL from the HDHomeRun response.",
        false, text.empty() ? std::nullopt : std::optional<std::string>(text));
  }
  if (parts.hostname.empty()) {
    throw HdhrError("Refusing to fetch a URL without a hostname.", false, text);
  }
  if (allowed_hostname) {
    if (to_lower(parts.hostname) != to_lower(*allowed_hostname)) {
      throw HdhrError(
          "HDHomeRun returned a lineup URL on a different host; ignoring it.",
          false, text);
    }
  }
  return join_url(parts);
}

nlohmann::json http_get_json(const std::string& url, double timeout) {
  HttpRequest request;
  request.url = url;
  request.timeout = timeout;
  return http_request_json(request);
}

nlohmann::json http_request_json(const HttpRequest& request) {
  const HttpService& svc = request.service ? *request.service : hdhr_http_service();
  const std::string& url = request.url;
  const std::string& method = request.method;
  const std::string safe_url = validate_fetch_url(url);
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(),
                                                           &curl_easy_cleanup);
  if (!curl) {
    throw HdhrError("Could not initialize HTTP client.", true, url);
  }
  Body body;
  body.max_bytes = request.max_bytes;
  long http_code = 0;
  curl_easy_setopt(curl.get(), CURLOPT_URL, safe_url.c_str());
  curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
  curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "tv-cpp/1.0");
  // curl_easy_setopt is variadic: the value must be exactly a long. (Passing
  // the double directly left the timeouts unset, so requests could hang.)
  const long timeout_ms = std::max(1L, static_cast<long>(request.timeout * 1000.0));
  curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, timeout_ms);
  curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, timeout_ms);
  curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
  curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
  // Defense in depth: only allow http(s) even if a future change weakens
  // validate_fetch_url.
#if LIBCURL_VERSION_NUM >= 0x075500
  curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http,https");
  curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
  curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS,
                   static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
  curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS,
                   static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
  curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, curl_write);
  curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &body);

  std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
      curl_slist_append(nullptr, "Accept: application/json"),
      &curl_slist_free_all);
  for (const auto& header : request.headers) {
    headers.reset(curl_slist_append(headers.release(), header.c_str()));
  }
  if (method == "POST") {
    headers.reset(
        curl_slist_append(headers.release(), "Content-Type: application/json"));
    const std::string& payload = request.body ? *request.body : std::string();
    curl_easy_setopt(curl.get(), CURLOPT_POST, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(payload.size()));
    curl_easy_setopt(curl.get(), CURLOPT_COPYPOSTFIELDS, payload.c_str());
  } else if (method != "GET") {
    throw HdhrError("Unsupported HTTP method " + method + ".", false, url);
  }
  curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
  if (log::enabled(log::kNet, log::Level::trace)) {
    curl_easy_setopt(curl.get(), CURLOPT_DEBUGFUNCTION, curl_trace);
    curl_easy_setopt(curl.get(), CURLOPT_VERBOSE, 1L);
  }

  TV_LOG_DEBUG(log::kNet, "{} {} (timeout {}s)", method, safe_url, request.timeout);
  const auto started = std::chrono::steady_clock::now();
  const CURLcode rc = curl_easy_perform(curl.get());
  curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &http_code);
  TV_LOG_DEBUG(log::kNet, "{} {} -> curl={} http={} bytes={} in {} ms", method,
               safe_url, static_cast<int>(rc), http_code, body.text.size(),
               std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - started)
                   .count());

  if (rc == CURLE_WRITE_ERROR && body.text.size() > request.max_bytes) {
    TV_LOG_ERROR(log::kNet, "Response from {} exceeded {} bytes", url,
                 request.max_bytes);
    throw HdhrError(svc.name + " response was too large to process.", false, url);
  }
  if (rc == CURLE_COULDNT_RESOLVE_HOST) {
    raise_connectivity("Could not resolve " + svc.the +
                           " hostname. Check the address and DNS.",
                       url);
  }
  if (rc == CURLE_COULDNT_CONNECT) {
    raise_connectivity("Connection refused by " + svc.the + ". " + svc.refused_hint,
                       url);
  }
  if (rc == CURLE_OPERATION_TIMEDOUT) {
    raise_connectivity(
        "Timed out waiting for " + svc.the + ". Check network connectivity.", url);
  }
  if (rc == CURLE_SSL_CONNECT_ERROR || rc == CURLE_PEER_FAILED_VERIFICATION) {
    raise_connectivity("TLS/SSL error talking to " + svc.the + ".", url);
  }
  if (rc != CURLE_OK) {
    raise_connectivity(
        "Could not reach " + svc.reach + ": " + curl_easy_strerror(rc), url);
  }
  const int status = static_cast<int>(http_code);
  if (http_code >= 400) {
    TV_LOG_WARN(log::kNet, "HTTP {} from {}", http_code, url);
  }
  if (http_code == 404) {
    throw HdhrError(svc.name + " endpoint not found (404). " + svc.not_found_hint,
                    false, url, status);
  }
  if (http_code >= 500) {
    throw HdhrError(svc.name + " reported a server error (HTTP " +
                        std::to_string(http_code) + "). " + svc.server_error_hint,
                    false, url, status);
  }
  if (http_code >= 400) {
    throw HdhrError(svc.name + " returned HTTP " + std::to_string(http_code) + ".",
                    false, url, status);
  }
  if (body.text.empty() ||
      std::all_of(body.text.begin(), body.text.end(),
                  [](unsigned char c) { return std::isspace(c); })) {
    if (request.allow_empty) {
      return nullptr;
    }
    throw HdhrError(svc.name + " returned an empty response.", false, url, status);
  }
  try {
    return nlohmann::json::parse(body.text);
  } catch (const nlohmann::json::parse_error& exc) {
    TV_LOG_ERROR(log::kNet, "Invalid JSON from {}: {}", url, exc.what());
    throw HdhrError(svc.name + " returned invalid JSON.", false, url, status);
  }
}

std::vector<HdhrChannel> parse_lineup(const nlohmann::json& payload) {
  nlohmann::json items;
  if (payload.is_object()) {
    const auto scan = payload.value("ScanInProgress", nlohmann::json(nullptr));
    if (scan == 1 || scan == true || scan == "1") {
      TV_LOG_WARN(log::kHdhr, "HDHomeRun reports a channel scan is in progress");
      throw HdhrError(
          "HDHomeRun is scanning channels. Try again when the scan finishes.");
    }
    if (payload.contains("Channels")) {
      items = payload["Channels"];
    } else if (payload.contains("channels")) {
      items = payload["channels"];
    } else {
      items = nlohmann::json::array();
    }
  } else if (payload.is_array()) {
    items = payload;
  } else {
    throw HdhrError("Unexpected lineup.json format from the HDHomeRun.");
  }
  if (!items.is_array()) {
    throw HdhrError("Unexpected lineup.json format from the HDHomeRun.");
  }

  std::vector<HdhrChannel> channels;
  int skipped = 0;
  for (const auto& item : items) {
    if (!item.is_object()) {
      ++skipped;
      continue;
    }
    std::string url;
    if (item.contains("URL") && item["URL"].is_string()) {
      url = trim_copy(item["URL"].get<std::string>());
    } else if (item.contains("url") && item["url"].is_string()) {
      url = trim_copy(item["url"].get<std::string>());
    }
    if (url.empty()) {
      ++skipped;
      continue;
    }
    HdhrChannel channel;
    channel.url = url;
    if (item.contains("GuideNumber")) {
      channel.guide_number =
          trim_copy(item["GuideNumber"].is_string()
                        ? item["GuideNumber"].get<std::string>()
                        : item["GuideNumber"].dump());
    } else if (item.contains("guideNumber")) {
      channel.guide_number =
          trim_copy(item["guideNumber"].is_string()
                        ? item["guideNumber"].get<std::string>()
                        : item["guideNumber"].dump());
    }
    if (item.contains("GuideName")) {
      channel.guide_name =
          trim_copy(item["GuideName"].is_string()
                        ? item["GuideName"].get<std::string>()
                        : item["GuideName"].dump());
    } else if (item.contains("guideName")) {
      channel.guide_name =
          trim_copy(item["guideName"].is_string()
                        ? item["guideName"].get<std::string>()
                        : item["guideName"].dump());
    }
    channel.signal_strength = percent_field(item, "SignalStrength");
    channel.signal_quality = percent_field(item, "SignalQuality");
    if (item.contains("Tags")) {
      channel.tags = parse_tags(item["Tags"]);
    } else if (item.contains("tags")) {
      channel.tags = parse_tags(item["tags"]);
    }
    channels.push_back(std::move(channel));
  }
  if (skipped) {
    TV_LOG_INFO(log::kHdhr, "Skipped {} lineup entries without usable URLs",
                skipped);
  }
  TV_LOG_DEBUG(log::kHdhr, "Parsed {} lineup entries ({} skipped)",
               channels.size(), skipped);
  return channels;
}

std::string resolve_lineup_url(const std::string& base_url, double timeout,
                               const JsonGetter& getter_arg) {
  const JsonGetter getter = getter_arg ? getter_arg : default_getter();
  const std::string base = normalize_device_url(base_url);
  UrlParts base_parts;
  parse_url(base, base_parts);
  const std::string discover_url = base + "/discover.json";
  nlohmann::json data;
  try {
    data = getter(discover_url, timeout);
  } catch (const HdhrError& exc) {
    if (exc.connectivity()) {
      throw;
    }
    TV_LOG_WARN(log::kHdhr,
                "discover.json unavailable for {} ({}); falling back to "
                "lineup.json",
                base, exc.what());
    return base + "/lineup.json";
  }

  if (data.is_object()) {
    std::string lineup;
    if (data.contains("LineupURL") && data["LineupURL"].is_string()) {
      lineup = trim_copy(data["LineupURL"].get<std::string>());
    } else if (data.contains("lineupURL") && data["lineupURL"].is_string()) {
      lineup = trim_copy(data["lineupURL"].get<std::string>());
    }
    if (!lineup.empty()) {
      try {
        const std::string safe =
            validate_fetch_url(lineup, base_parts.hostname);
        TV_LOG_DEBUG(log::kHdhr, "Resolved lineup URL via discover.json: {}",
                     safe);
        return safe;
      } catch (const HdhrError& exc) {
        TV_LOG_WARN(log::kHdhr,
                    "Ignoring untrusted LineupURL {}: {}; using local fallback",
                    lineup, exc.what());
        return base + "/lineup.json";
      }
    }
    TV_LOG_WARN(log::kHdhr, "discover.json missing LineupURL for {}", base);
  } else {
    TV_LOG_WARN(log::kHdhr, "discover.json was not an object for {}", base);
  }
  return base + "/lineup.json";
}

std::vector<HdhrChannel> fetch_lineup(const std::string& user_url, double timeout,
                                      const JsonGetter& getter_arg) {
  const JsonGetter getter = getter_arg ? getter_arg : default_getter();
  TV_LOG_INFO(log::kHdhr, "Fetching HDHomeRun lineup for {}", user_url);
  try {
    std::string text = trim_copy(user_url);
    if (text.find("://") == std::string::npos) {
      text = "http://" + text;
    }
    UrlParts parts;
    parse_url(text, parts);
    std::string path = parts.path;
    while (!path.empty() && path.back() == '/') {
      path.pop_back();
    }
    std::string lineup_url;
    if (ends_with(path, "/lineup.json")) {
      if ((parts.scheme != "http" && parts.scheme != "https") ||
          parts.netloc.empty()) {
        throw HdhrError("Enter a valid http:// URL or IP address.");
      }
      parts.path = path;
      lineup_url = validate_fetch_url(join_url(parts));
    } else {
      lineup_url = resolve_lineup_url(user_url, timeout, getter);
    }
    const auto payload = getter(lineup_url, timeout);
    auto channels = parse_lineup(payload);
    if (channels.empty()) {
      throw HdhrError(
          "No channels found in the HDHomeRun lineup. "
          "Confirm a channel scan has been completed on the device.",
          false, lineup_url);
    }
    TV_LOG_INFO(log::kHdhr, "Fetched {} channel(s) from {}", channels.size(),
                lineup_url);
    return channels;
  } catch (const HdhrError&) {
    throw;
  } catch (const std::exception& exc) {
    TV_LOG_ERROR(log::kHdhr, "Unexpected failure fetching lineup: {}",
                 log::describe(exc));
    throw HdhrError(std::string("Unexpected error talking to the HDHomeRun: ") +
                    exc.what());
  }
}

}  // namespace tv
