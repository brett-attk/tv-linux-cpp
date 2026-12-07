#pragma once

#include "model/channel.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace tv {

namespace fs = std::filesystem;

class ChannelStore {
 public:
  explicit ChannelStore(fs::path path = {});

  virtual ~ChannelStore() = default;

  void load();
  /**
   * Persists the list: hands the file's new text to the save hook when one is
   * set (the app queues it on a background writer), otherwise writes it now.
   * Without a hook, failures throw std::system_error and mutators roll back.
   */
  virtual void save();

  /** Receives (file path, new contents) on every save; must not throw. */
  using SaveHook = std::function<void(const fs::path& path, std::string text)>;
  void set_save_hook(SaveHook hook) { save_hook_ = std::move(hook); }

  /** The channels file's contents for the current list. */
  std::string serialize() const;

  /** Display order: virtual channels, then the rest; favorites first in each. */
  std::vector<Channel> list() const;
  std::optional<Channel> get(const std::string& channel_id) const;
  int index_of(const std::string& channel_id) const;

  Channel add(const std::string& name, const std::string& url);
  std::optional<Channel> update(const std::string& channel_id,
                                const std::string& name,
                                const std::string& url);
  std::optional<Channel> set_favorite(const std::string& channel_id,
                                      bool favorite);
  bool remove(const std::string& channel_id);
  std::optional<Channel> neighbor(const std::string& channel_id,
                                  int delta) const;

  const fs::path& path() const { return path_; }

 protected:
  fs::path path_;
  std::vector<Channel> channels_;

 private:
  Channel* find_mut(const std::string& channel_id);
  SaveHook save_hook_;
  static std::string new_id();
  static std::string trim(std::string s);
};

}  // namespace tv
