#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace tv {

constexpr double kHdhrDefaultTimeout = 8.0;
constexpr size_t kHdhrMaxResponseBytes = 2'000'000;

struct HdhrChannel {
  std::string guide_number;
  std::string guide_name;
  std::string url;
  std::vector<std::string> tags;
  // 0-100, recorded by the device at its last channel scan.
  std::optional<int> signal_strength;
  std::optional<int> signal_quality;

  bool has_drm() const;
  std::string display_name() const;
};

class HdhrError : public std::runtime_error {
 public:
  explicit HdhrError(std::string message, bool connectivity = false,
                     std::optional<std::string> url = std::nullopt,
                     int http_status = 0);

  bool connectivity() const { return connectivity_; }
  const std::optional<std::string>& url() const { return url_; }
  /** HTTP status of a failed request (0 when the request never completed). */
  int http_status() const { return http_status_; }

 private:
  bool connectivity_;
  std::optional<std::string> url_;
  int http_status_;
};

/** Wording for errors from http_request_json, per kind of server. */
struct HttpService {
  std::string name;               // "HDHomeRun"
  std::string the;                // "the HDHomeRun"
  std::string reach;              // "the HDHomeRun device"
  std::string refused_hint;       // "Is the device powered on?"
  std::string not_found_hint;     // "Check the device address."
  std::string server_error_hint;  // "The device may be busy or scanning channels."
};

/** The wording http_get_json has always used. */
const HttpService& hdhr_http_service();

struct HttpRequest {
  std::string method = "GET";  // GET or POST
  std::string url;
  /** Extra request headers, "Name: value". Values are never logged. */
  std::vector<std::string> headers;
  /** JSON request body (POST). */
  std::optional<std::string> body;
  double timeout = 8.0;
  size_t max_bytes = 2'000'000;
  /** A 2xx reply with no body gives null instead of an error (e.g. 204). */
  bool allow_empty = false;
  const HttpService* service = nullptr;  // null: hdhr_http_service()
};

/**
 * Performs one request and parses the JSON reply. Only http(s) URLs are
 * fetched and redirects are not followed. Throws HdhrError with wording from
 * `service`; connectivity() marks network failures, http_status() the status.
 */
nlohmann::json http_request_json(const HttpRequest& request);

using JsonGetter = std::function<nlohmann::json(const std::string& url,
                                                double timeout)>;

std::string normalize_device_url(const std::string& user_input);
std::string validate_fetch_url(
    const std::string& url,
    const std::optional<std::string>& allowed_hostname = std::nullopt);

nlohmann::json http_get_json(const std::string& url, double timeout);
std::vector<HdhrChannel> parse_lineup(const nlohmann::json& payload);

std::string resolve_lineup_url(const std::string& base_url,
                               double timeout = kHdhrDefaultTimeout,
                               const JsonGetter& getter = {});

std::vector<HdhrChannel> fetch_lineup(const std::string& user_url,
                                      double timeout = kHdhrDefaultTimeout,
                                      const JsonGetter& getter = {});

}  // namespace tv
