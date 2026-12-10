#include "badge_cache.hpp"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

namespace ra::media {

void BadgeCache::configure(std::filesystem::path cache_dir,
                           ra::net::HttpClient *http) {
  std::lock_guard<std::mutex> lk(mutex_);
  cache_dir_ = std::move(cache_dir);
  http_ = http;
  if (!cache_dir_.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(cache_dir_, ec);
  }
}

void BadgeCache::clear_memory() {
  std::lock_guard<std::mutex> lk(mutex_);
  ++generation_;
  entries_.clear();
}

std::string BadgeCache::sanitize_key(const std::string &key) {
  std::string out;
  out.reserve(key.size());
  for (unsigned char c : key) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '-') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('_');
    }
  }
  return out;
}

bool BadgeCache::decode_and_resize_rgba32(
    const uint8_t *file_bytes, size_t file_size,
    std::array<uint8_t, RA_BADGE_RGBA_BYTES> &out_rgba) {
  if (!file_bytes || file_size == 0) {
    return false;
  }
  int w = 0, h = 0, channels = 0;
  stbi_uc *pixels = stbi_load_from_memory(
      file_bytes, static_cast<int>(file_size), &w, &h, &channels, 4);
  if (!pixels || w <= 0 || h <= 0) {
    if (pixels) {
      stbi_image_free(pixels);
    }
    return false;
  }

  if (w == RA_BADGE_DIM && h == RA_BADGE_DIM) {
    std::copy_n(pixels, RA_BADGE_RGBA_BYTES, out_rgba.data());
  } else {
    // Bilinear resample to 64x64 RGBA32
    for (int dy = 0; dy < RA_BADGE_DIM; ++dy) {
      float sy = (static_cast<float>(dy) + 0.5f) *
                     (static_cast<float>(h) / RA_BADGE_DIM) -
                 0.5f;
      int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, h - 1);
      int y1 = std::clamp(y0 + 1, 0, h - 1);
      float fy = std::clamp(sy - static_cast<float>(y0), 0.0f, 1.0f);

      for (int dx = 0; dx < RA_BADGE_DIM; ++dx) {
        float sx = (static_cast<float>(dx) + 0.5f) *
                       (static_cast<float>(w) / RA_BADGE_DIM) -
                   0.5f;
        int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, w - 1);
        int x1 = std::clamp(x0 + 1, 0, w - 1);
        float fx = std::clamp(sx - static_cast<float>(x0), 0.0f, 1.0f);

        const uint8_t *p00 = pixels + (y0 * w + x0) * 4;
        const uint8_t *p10 = pixels + (y0 * w + x1) * 4;
        const uint8_t *p01 = pixels + (y1 * w + x0) * 4;
        const uint8_t *p11 = pixels + (y1 * w + x1) * 4;

        uint8_t *dst = out_rgba.data() + (dy * RA_BADGE_DIM + dx) * 4;
        for (int c = 0; c < 4; ++c) {
          float top = static_cast<float>(p00[c]) * (1.0f - fx) +
                      static_cast<float>(p10[c]) * fx;
          float bot = static_cast<float>(p01[c]) * (1.0f - fx) +
                      static_cast<float>(p11[c]) * fx;
          float val = top * (1.0f - fy) + bot * fy;
          dst[c] = static_cast<uint8_t>(
              std::clamp(static_cast<int>(val + 0.5f), 0, 255));
        }
      }
    }
  }

  stbi_image_free(pixels);
  return true;
}

    bool BadgeCache::try_load_from_disk_at(
        const std::filesystem::path &cache_dir,
        const std::string &sanitized_key,
        std::array<uint8_t, RA_BADGE_RGBA_BYTES> &out_rgba) {
      if (cache_dir.empty() || sanitized_key.empty()) {
        return false;
      }
        auto path = cache_dir / (sanitized_key + ".img");
        std::ifstream in(path, std::ios::binary | std::ios::ate);
        if (!in.is_open()) {
          return false;
        }
          std::streampos sz = in.tellg();
          if (sz <= 0 || sz > 4 * 1024 * 1024) {
            return false;
          }
          std::vector<uint8_t> buf(static_cast<size_t>(sz));
          in.seekg(0, std::ios::beg);
          if (!in.read(reinterpret_cast<char *>(buf.data()),
                       static_cast<std::streamsize>(buf.size()))) {
            return false;
          }
          return decode_and_resize_rgba32(buf.data(), buf.size(), out_rgba);
        }

            void BadgeCache::save_to_disk_at(
                const std::filesystem::path &cache_dir,
                const std::string &sanitized_key, const std::string &bytes) {
              if (cache_dir.empty() || sanitized_key.empty() || bytes.empty()) {
                return;
              }
              std::error_code ec;
              std::filesystem::create_directories(cache_dir, ec);
              auto path = cache_dir / (sanitized_key + ".img");
              std::ofstream out(path, std::ios::binary | std::ios::trunc);
              if (out.is_open()) {
                out.write(bytes.data(),
                          static_cast<std::streamsize>(bytes.size()));
              }
            }

            void BadgeCache::request_badge(const std::string &badge_key,
                                           const std::string &url) {
              if (badge_key.empty()) {
                return;
              }

              std::string skey = sanitize_key(badge_key);
              ra::net::HttpClient *http = nullptr;
              std::filesystem::path cache_dir;
              uint64_t gen = 0;

              {
                std::lock_guard<std::mutex> lk(mutex_);
                auto it = entries_.find(badge_key);
                if (it != entries_.end()) {
                  if (it->second.state == EntryState::Ready ||
                      it->second.state == EntryState::Pending) {
                    return;
                  }
                  if (it->second.state == EntryState::Failed &&
                      it->second.url == url) {
                    return;
                  }
                }

                Entry &entry = entries_[badge_key];
                entry.state = EntryState::Pending;
                entry.url = url;

                gen = generation_;
                cache_dir = cache_dir_;
                http = http_;
              }

                if (http) {
                  http->enqueue_worker_task(
                      [this, gen, cache_dir = std::move(cache_dir), badge_key,
                       skey, url](const ra::net::WorkerFetchFn &fetch) {
                        std::array<uint8_t, RA_BADGE_RGBA_BYTES> decoded{};
                        bool ok =
                            try_load_from_disk_at(cache_dir, skey, decoded);
                        if (!ok && !url.empty() && fetch) {
                          ra::net::HttpResponse resp = fetch(url, {}, {});
                          if (resp.status_code == 200 && !resp.body.empty()) {
                            ok = decode_and_resize_rgba32(
                                reinterpret_cast<const uint8_t *>(
                                    resp.body.data()),
                                resp.body.size(), decoded);
                            if (ok) {
                              save_to_disk_at(cache_dir, skey, resp.body);
                            }
                          }
                        }

                        std::lock_guard<std::mutex> lk(mutex_);
                        if (generation_ != gen) {
                          return;
                        }
                        auto it = entries_.find(badge_key);
                        if (it == entries_.end()) {
                          return;
                        }
                        if (ok) {
                          it->second.rgba32 = decoded;
                          it->second.state = EntryState::Ready;
                        } else {
                          it->second.state = EntryState::Failed;
                        }
                      });
                  return;
                }

                std::array<uint8_t, RA_BADGE_RGBA_BYTES> decoded{};
                bool ok = try_load_from_disk_at(cache_dir, skey, decoded);
                std::lock_guard<std::mutex> lk(mutex_);
                if (generation_ != gen) {
                  return;
                }
                auto it = entries_.find(badge_key);
                if (it != entries_.end()) {
                  if (ok) {
                    it->second.rgba32 = decoded;
                    it->second.state = EntryState::Ready;
                  } else {
                    it->second.state = EntryState::Failed;
                  }
    }
            }

            bool BadgeCache::is_cached_on_disk(const std::string &badge_key)
                const {
              if (badge_key.empty()) {
                return false;
              }
              std::string skey = sanitize_key(badge_key);
              std::lock_guard<std::mutex> lk(mutex_);
              if (cache_dir_.empty() || skey.empty()) {
                return false;
              }
              auto path = cache_dir_ / (skey + ".img");
              std::error_code ec;
              return std::filesystem::exists(path, ec) &&
                     std::filesystem::file_size(path, ec) > 0 && !ec;
            }

            RaBadgeFetchResult BadgeCache::try_copy_rgba32(
                const std::string &badge_key, uint8_t *dst_rgba32) {
              if (badge_key.empty() || !dst_rgba32) {
                return RA_BADGE_FETCH_FAILED;
              }

              std::lock_guard<std::mutex> lk(mutex_);
              auto it = entries_.find(badge_key);
              if (it == entries_.end()) {
                return RA_BADGE_FETCH_FAILED;
              }
              if (it->second.state == EntryState::Pending) {
                return RA_BADGE_FETCH_PENDING;
              }
              if (it->second.state == EntryState::Failed) {
                return RA_BADGE_FETCH_FAILED;
              }
              std::copy_n(it->second.rgba32.data(), RA_BADGE_RGBA_BYTES,
                          dst_rgba32);
              return RA_BADGE_FETCH_READY;
            }

          } // namespace ra::media
