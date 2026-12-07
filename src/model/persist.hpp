#pragma once

#include <atomic>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include <sys/stat.h>
#include <unistd.h>

namespace tv {

/**
 * Runs a store change and returns its result, or the error to show. Any
 * exception becomes an error (a system_error is passed through as it is), so
 * nothing thrown by a change can escape into a UI event handler.
 */
template <typename T>
std::pair<std::optional<T>, std::optional<std::system_error>> try_store_write(
    const std::function<T()>& action) {
  try {
    return {action(), std::nullopt};
  } catch (const std::system_error& exc) {
    return {std::nullopt, exc};
  } catch (const std::exception& exc) {
    return {std::nullopt,
            std::system_error(std::make_error_code(std::errc::invalid_argument), exc.what())};
  }
}

/**
 * Replaces `path` with `text` atomically (temp file + rename), creating the
 * parent directory. `owner_only` makes the file 0600 before anything is
 * written to it. Throws std::system_error / filesystem_error on failure.
 */
inline void write_file_atomic(const std::filesystem::path& path, const std::string& text,
                              bool owner_only) {
  std::filesystem::create_directories(path.parent_path());
  // Unique per write, so two background saves of one file cannot interleave.
  static std::atomic<unsigned> counter{0};
  const auto tmp = std::filesystem::path(path.string() + ".tmp" +
                                         std::to_string(::getpid()) + "-" +
                                         std::to_string(counter++));
  {
    std::ofstream out(tmp, std::ios::trunc);
    if (!out) {
      throw std::system_error(errno, std::generic_category(),
                              "Failed to write " + path.filename().string());
    }
    if (owner_only) {
      ::chmod(tmp.c_str(), 0600);
    }
    out << text;
    out.flush();
    if (!out) {
      throw std::system_error(errno, std::generic_category(),
                              "Failed to write " + path.filename().string());
    }
  }
  try {
    std::filesystem::rename(tmp, path);
  } catch (...) {
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
    throw;
  }
}

}  // namespace tv
