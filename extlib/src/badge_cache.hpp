#pragma once

#include "http_client.hpp"
#include "ra_ipc.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>

namespace ra::media {

class BadgeCache {
public:
  BadgeCache() = default;

  void configure(std::filesystem::path cache_dir, ra::net::HttpClient *http);
  void clear_memory();

  // Registers URL for badge_key and starts disk check / async download if
  // needed.
  void request_badge(const std::string &badge_key, const std::string &url);

  // Returns true if the encoded badge file already exists on disk.
  bool is_cached_on_disk(const std::string &badge_key) const;

  // Copies 64x64 RGBA32 pixels into dst if ready.
  RaBadgeFetchResult try_copy_rgba32(const std::string &badge_key,
                                     uint8_t *dst_rgba32);

private:
  enum class EntryState { Pending = 0, Ready = 1, Failed = 2 };

  struct Entry {
    EntryState state = EntryState::Pending;
    std::string url;
    std::array<uint8_t, RA_BADGE_RGBA_BYTES> rgba32{};
  };

  static std::string sanitize_key(const std::string &key);
  static bool
  decode_and_resize_rgba32(const uint8_t *file_bytes, size_t file_size,
                           std::array<uint8_t, RA_BADGE_RGBA_BYTES> &out_rgba);
  static bool
  try_load_from_disk_at(const std::filesystem::path &cache_dir,
                        const std::string &sanitized_key,
                        std::array<uint8_t, RA_BADGE_RGBA_BYTES> &out_rgba);
  static void save_to_disk_at(const std::filesystem::path &cache_dir,
                              const std::string &sanitized_key,
                              const std::string &bytes);

  mutable std::mutex mutex_;
  std::filesystem::path cache_dir_;
  ra::net::HttpClient *http_ = nullptr;
  uint64_t generation_ = 0;
  std::unordered_map<std::string, Entry> entries_;
};

} // namespace ra::media
