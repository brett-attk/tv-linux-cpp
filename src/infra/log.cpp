#include "infra/log.hpp"

#include "infra/paths.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <typeinfo>
#include <unordered_map>
#include <vector>

#include <cxxabi.h>
#include <pthread.h>
#include <unistd.h>

#include <spdlog/details/fmt_helper.h>
#include <spdlog/details/log_msg_buffer.h>
#include <spdlog/details/os.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

namespace tv::log {
namespace {

constexpr const char* kFilePattern =
    "%Y-%m-%d %H:%M:%S.%e %-8l [%n] (%t %k) %v%K";
constexpr const char* kConsolePattern = "%H:%M:%S.%e %^%-8l%$ [%n] %v%K";
constexpr std::size_t kMaxPending = 2000;

// ---- thread names ---------------------------------------------------------

std::mutex g_thread_names_mutex;
std::unordered_map<std::size_t, std::string> g_thread_names;

/**
 * Name of the thread with OS id `tid`. Resolved from the id stored in the
 * message (not the formatting thread) so backtrace lines replayed later still
 * show the thread that logged them. Threads we did not name (GLib, mpv
 * internals) are looked up in /proc once and cached.
 */
std::string thread_name_for(std::size_t tid) {
  std::lock_guard<std::mutex> lock(g_thread_names_mutex);
  const auto it = g_thread_names.find(tid);
  if (it != g_thread_names.end()) {
    return it->second;
  }
  std::string name;
  std::ifstream comm("/proc/self/task/" + std::to_string(tid) + "/comm");
  if (!std::getline(comm, name) || name.empty()) {
    name = "?";
  }
  g_thread_names.emplace(tid, name);
  return name;
}

// ---- pattern flags --------------------------------------------------------

void append(std::string_view text, spdlog::memory_buf_t& dest) {
  dest.append(text.data(), text.data() + text.size());
}

/** %k: the logging thread's name. */
class ThreadNameFlag final : public spdlog::custom_flag_formatter {
 public:
  void format(const spdlog::details::log_msg& msg, const std::tm&,
              spdlog::memory_buf_t& dest) override {
    append(thread_name_for(msg.thread_id), dest);
  }
  std::unique_ptr<custom_flag_formatter> clone() const override {
    return std::make_unique<ThreadNameFlag>();
  }
};

/** %K: " (file.cpp:123)" when the call site is known, else nothing. */
class SourceFlag final : public spdlog::custom_flag_formatter {
 public:
  void format(const spdlog::details::log_msg& msg, const std::tm&,
              spdlog::memory_buf_t& dest) override {
    if (msg.source.empty()) {
      return;
    }
    std::string_view file(msg.source.filename);
    const auto slash = file.find_last_of('/');
    if (slash != std::string_view::npos) {
      file.remove_prefix(slash + 1);
    }
    append(" (", dest);
    append(file, dest);
    append(":", dest);
    spdlog::details::fmt_helper::append_int(msg.source.line, dest);
    append(")", dest);
  }
  std::unique_ptr<custom_flag_formatter> clone() const override {
    return std::make_unique<SourceFlag>();
  }
};

std::unique_ptr<spdlog::formatter> make_formatter(const char* pattern) {
  auto formatter = std::make_unique<spdlog::pattern_formatter>();
  formatter->add_flag<ThreadNameFlag>('k');
  formatter->add_flag<SourceFlag>('K');
  formatter->set_pattern(pattern);
  return formatter;
}

// ---- router ---------------------------------------------------------------

struct Thresholds {
  Level global = kDefaultLevel;
  std::map<std::string, Level, std::less<>> components;

  Level for_component(std::string_view name) const {
    const auto it = components.find(name);
    return it == components.end() ? global : it->second;
  }
};

/**
 * The single sink every component logger writes to. It applies the
 * per-component threshold, keeps suppressed lines for the backtrace, buffers
 * everything before init, and fans out to the real outputs.
 */
class Router final : public spdlog::sinks::base_sink<std::mutex> {
 public:
  void configure(std::vector<spdlog::sink_ptr> outputs, Thresholds thresholds,
                 std::size_t backtrace_lines) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& out : outputs_) {
      out->flush();
    }
    outputs_ = std::move(outputs);
    thresholds_ = std::move(thresholds);
    ring_capacity_ = backtrace_lines;
    while (ring_.size() > ring_capacity_) {
      ring_.pop_front();
    }
    started_ = true;
    std::deque<spdlog::details::log_msg_buffer> pending;
    pending.swap(pending_);
    for (const auto& msg : pending) {
      route(msg);
    }
  }

  void set_thresholds(Thresholds thresholds) {
    std::lock_guard<std::mutex> lock(mutex_);
    thresholds_ = std::move(thresholds);
  }

  void stop() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& out : outputs_) {
      out->flush();
    }
    outputs_.clear();
    ring_.clear();
    started_ = false;
  }

 protected:
  void sink_it_(const spdlog::details::log_msg& msg) override {
    if (!started_) {
      pending_.emplace_back(msg);
      if (pending_.size() > kMaxPending) {
        pending_.pop_front();
      }
      return;
    }
    route(msg);
  }

  void flush_() override {
    for (auto& out : outputs_) {
      out->flush();
    }
  }

 private:
  void route(const spdlog::details::log_msg& msg) {
    const std::string_view name(msg.logger_name.data(), msg.logger_name.size());
    if (msg.level < thresholds_.for_component(name)) {
      if (ring_capacity_ > 0) {
        ring_.emplace_back(msg);
        if (ring_.size() > ring_capacity_) {
          ring_.pop_front();
        }
      }
      return;
    }
    if (msg.level >= Level::err && !ring_.empty()) {
      write_backtrace();
    }
    emit(msg);
    // Flush every written line: volume is low, and nothing that was logged
    // is lost if the process crashes right after.
    for (auto& out : outputs_) {
      out->flush();
    }
  }

  void write_backtrace() {
    const std::string begin = "---- backtrace: " + std::to_string(ring_.size()) +
                              " suppressed line(s) before this error ----";
    emit(spdlog::details::log_msg("log", Level::info, begin));
    for (const auto& line : ring_) {
      emit(line);
    }
    emit(spdlog::details::log_msg("log", Level::info, "---- end backtrace ----"));
    ring_.clear();
  }

  void emit(const spdlog::details::log_msg& msg) {
    for (auto& out : outputs_) {
      if (out->should_log(msg.level)) {
        out->log(msg);
      }
    }
  }

  bool started_ = false;
  std::vector<spdlog::sink_ptr> outputs_;
  Thresholds thresholds_;
  std::size_t ring_capacity_ = 256;
  std::deque<spdlog::details::log_msg_buffer> ring_;
  std::deque<spdlog::details::log_msg_buffer> pending_;
};

// ---- global state ---------------------------------------------------------

struct State {
  std::mutex mutex;
  std::map<std::string, std::shared_ptr<spdlog::logger>, std::less<>> loggers;
  Thresholds thresholds;
  std::size_t backtrace_lines = 256;
  fs::path file;
  std::shared_ptr<Router> router = std::make_shared<Router>();
};

// Leaked on purpose: logging must keep working during static destruction.
State& state() {
  static State* instance = new State;
  return *instance;
}

/** Level at which a logger hands messages to the router. */
Level capture_level(const State& s, Level threshold) {
  if (threshold == Level::off || s.backtrace_lines == 0) {
    return threshold;
  }
  return std::min(threshold, Level::debug);
}

void apply_levels_locked(State& s) {
  for (auto& [name, logger] : s.loggers) {
    logger->set_level(capture_level(s, s.thresholds.for_component(name)));
  }
  s.router->set_thresholds(s.thresholds);
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
    text.remove_suffix(1);
  }
  return text;
}

}  // namespace

// ---- level specs ----------------------------------------------------------

void LevelSpec::merge(const LevelSpec& other) {
  if (other.global) {
    global = other.global;
  }
  for (const auto& [name, lvl] : other.components) {
    components[name] = lvl;
  }
}

std::optional<Level> parse_level(std::string_view name) {
  std::string lower(trim(name));
  for (char& c : lower) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  if (lower == "trace") return Level::trace;
  if (lower == "debug") return Level::debug;
  if (lower == "info") return Level::info;
  if (lower == "warn" || lower == "warning") return Level::warn;
  if (lower == "error" || lower == "err") return Level::err;
  if (lower == "critical" || lower == "fatal") return Level::critical;
  if (lower == "off" || lower == "none") return Level::off;
  return std::nullopt;
}

LevelSpec parse_level_spec(std::string_view spec) {
  LevelSpec out;
  while (!spec.empty()) {
    const auto comma = spec.find(',');
    const std::string_view item = trim(spec.substr(0, comma));
    spec = comma == std::string_view::npos ? std::string_view{}
                                           : spec.substr(comma + 1);
    if (item.empty()) {
      continue;
    }
    const auto eq = item.find('=');
    if (eq == std::string_view::npos) {
      const auto lvl = parse_level(item);
      if (!lvl) {
        throw std::invalid_argument("unknown log level '" + std::string(item) +
                                    "'");
      }
      out.global = lvl;
      continue;
    }
    const std::string_view name = trim(item.substr(0, eq));
    const std::string_view value = trim(item.substr(eq + 1));
    if (name.empty()) {
      throw std::invalid_argument("missing component name in '" +
                                  std::string(item) + "'");
    }
    const auto lvl = parse_level(value);
    if (!lvl) {
      throw std::invalid_argument("unknown log level '" + std::string(value) +
                                  "' for component '" + std::string(name) + "'");
    }
    out.components[std::string(name)] = *lvl;
  }
  return out;
}

CliOptions consume_cli_args(int& argc, char** argv) {
  CliOptions options;
  auto apply_spec = [&](std::string_view value) {
    try {
      options.levels.merge(parse_level_spec(value));
    } catch (const std::invalid_argument& exc) {
      options.error = std::string("--log-level: ") + exc.what();
    }
  };
  int out = 1;
  bool passthrough = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (passthrough) {
      argv[out++] = argv[i];
      continue;
    }
    if (arg == "--") {
      passthrough = true;
      argv[out++] = argv[i];
    } else if (arg == "-v" || arg == "--verbose") {
      options.verbose = true;
    } else if (arg.rfind("--log-level=", 0) == 0) {
      apply_spec(arg.substr(std::string_view("--log-level=").size()));
    } else if (arg == "--log-level") {
      if (i + 1 < argc) {
        apply_spec(argv[++i]);
      } else {
        options.error = "--log-level requires a value";
      }
    } else {
      argv[out++] = argv[i];
    }
  }
  argc = out;
  argv[argc] = nullptr;
  return options;
}

// ---- lifecycle ------------------------------------------------------------

void init(const Config& config) {
  State& s = state();
  std::vector<spdlog::sink_ptr> outputs;
  std::optional<std::string> file_error;
  fs::path file =
      config.file_enabled
          ? (config.file.empty() ? Paths::log_file() : config.file)
          : fs::path();

  if (config.file_enabled) {
    try {
      auto sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
          file.string(), config.max_file_bytes,
          std::max<std::size_t>(config.max_files, 1));
      sink->set_formatter(make_formatter(kFilePattern));
      outputs.push_back(std::move(sink));
    } catch (const std::exception& exc) {
      file_error = exc.what();
      file.clear();
    }
  }

  const bool console = config.console.value_or(isatty(STDERR_FILENO) == 1);
  if (console || file_error) {
    auto sink = std::make_shared<spdlog::sinks::stderr_color_sink_mt>();
    sink->set_formatter(make_formatter(kConsolePattern));
    outputs.push_back(std::move(sink));
  }

  if (config.extra_sink) {
    config.extra_sink->set_formatter(make_formatter(kFilePattern));
    outputs.push_back(config.extra_sink);
  }

  {
    std::lock_guard<std::mutex> lock(s.mutex);
    s.thresholds.global = config.levels.global.value_or(kDefaultLevel);
    s.thresholds.components = config.levels.components;
    s.backtrace_lines = config.backtrace_lines;
    s.file = file;
    s.router->configure(std::move(outputs), s.thresholds, config.backtrace_lines);
    apply_levels_locked(s);
  }

  if (file_error) {
    get(kApp)->error("Could not open log file {}: {}; logging to stderr only",
                     (config.file.empty() ? Paths::log_file() : config.file)
                         .string(),
                     *file_error);
  }
}

void shutdown() {
  state().router->stop();
}

void flush() { state().router->flush(); }

std::shared_ptr<spdlog::logger> get(std::string_view component) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  const auto it = s.loggers.find(component);
  if (it != s.loggers.end()) {
    return it->second;
  }
  auto logger = std::make_shared<spdlog::logger>(std::string(component),
                                                 s.router);
  logger->set_level(capture_level(s, s.thresholds.for_component(component)));
  s.loggers.emplace(std::string(component), logger);
  return logger;
}

Level level(std::string_view component) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  return s.thresholds.for_component(component);
}

bool enabled(std::string_view component, Level lvl) {
  return lvl != Level::off && lvl >= level(component);
}

void set_level(Level lvl) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.thresholds.global = lvl;
  apply_levels_locked(s);
}

void set_level(std::string_view component, Level lvl) {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  s.thresholds.components[std::string(component)] = lvl;
  apply_levels_locked(s);
}

fs::path file_path() {
  State& s = state();
  std::lock_guard<std::mutex> lock(s.mutex);
  return s.file.empty() ? Paths::log_file() : s.file;
}

// ---- helpers --------------------------------------------------------------

std::string describe(const std::exception& exc) {
  const char* mangled = typeid(exc).name();
  int status = 0;
  char* demangled = abi::__cxa_demangle(mangled, nullptr, nullptr, &status);
  std::string type = (status == 0 && demangled) ? demangled : mangled;
  std::free(demangled);
  return std::string(exc.what()) + " [" + type + "]";
}

void set_thread_name(const char* name) {
  char buf[16] = {};
  std::snprintf(buf, sizeof(buf), "%s", name);
  pthread_setname_np(pthread_self(), buf);
  std::lock_guard<std::mutex> lock(g_thread_names_mutex);
  g_thread_names[spdlog::details::os::thread_id()] = buf;
}

void install_terminate_handler() {
  std::set_terminate([] {
    static std::atomic<bool> entered{false};
    if (!entered.exchange(true)) {
      std::string what = "no active exception";
      if (const auto eptr = std::current_exception()) {
        try {
          std::rethrow_exception(eptr);
        } catch (const std::exception& exc) {
          what = describe(exc);
        } catch (...) {
          what = "exception of unknown type";
        }
      }
      try {
        get(kApp)->critical("std::terminate called: {}", what);
        flush();
      } catch (...) {
      }
    }
    std::abort();
  });
}

}  // namespace tv::log
