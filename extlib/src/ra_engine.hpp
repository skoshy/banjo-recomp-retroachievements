#pragma once

#include "badge_cache.hpp"
#include "http_client.hpp"
#include "offline_store.hpp"
#include "ra_ipc.h"
#include "token_store.hpp"

#include <rc_client.h>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ra {

class RaEngine {
public:
  static constexpr uint32_t kMaxSyncFailuresPerEntry = 5;
  static constexpr uint64_t kDefaultSyncPaceMs = 1500;
  static constexpr uint64_t kDefaultReconnectInitialMs = 15000;
  static constexpr uint64_t kDefaultReconnectMaxMs = 60000;
  static constexpr uint64_t kDefaultBootRetryDelayMs = 250;
  static constexpr int kDefaultMaxBootAttempts = 2;

  RaEngine();
  ~RaEngine();

  RaEngine(const RaEngine &) = delete;
  RaEngine &operator=(const RaEngine &) = delete;

  // pool, token store, offline store, and badge cache. If api_host_override is
  // non-empty, routes API (and badge URLs if media_host_override is set) to the
  // given host (used by tests / local mock servers).
  bool init(const std::filesystem::path &data_dir,
            const std::string &api_host_override = {},
            const std::string &media_host_override = {});
  void shutdown();

  void set_options(bool encore_mode, bool unofficial_enabled,
                   bool debug_logging, bool offline_enabled = true);
  void set_sync_pace_ms(uint64_t pace_ms);
  void set_auto_reconnect_intervals_ms(uint64_t initial_ms, uint64_t max_ms);
  void set_boot_retry_config(int max_attempts, uint64_t delay_ms);

  // Must be called once per frame on the game thread with the active N64 rdram
  // base pointer.
  void tick(uint8_t *rdram, bool is_paused);

  // Authentication (token-only persistence; passwords are never stored).
  void login_with_password(const std::string &username,
                           const std::string &password);
  bool try_auto_login(const std::string &expected_username = {});
  bool has_saved_session() const;
  std::string get_saved_username() const;
  void logout();
  void reload_game();

  // Offline mode & queued sync controls
  bool start_offline_session();
  bool sync_now();
  void clear_offline_ledger();

  // Queries from MIPS mod
  RaStatusSnapshot get_status();
  bool poll_event(RaUiEvent &out_event);

  int32_t get_filtered_achievement_count(int32_t filter);
  bool get_filtered_achievement(int32_t filter, int32_t index,
                                RaAchievementEntry &out_entry);

  bool get_challenge(int32_t index, RaChallengeEntry &out_entry);
  RaProgressInfo get_progress();

  RaBadgeFetchResult fetch_badge_rgba32(const std::string &badge_key,
                                        uint8_t *dst_rgba32);

  const std::string &user_agent() const { return user_agent_; }
  rc_client_t *raw_client() const { return client_; }

  // Defense-in-depth check exposed for tests.
  static bool contains_hardcore_param(const char *url, const char *post_data);

private:
  static uint32_t RC_CCONV s_read_memory(uint32_t address, uint8_t *buffer,
                                         uint32_t num_bytes,
                                         rc_client_t *client);
  static void RC_CCONV s_server_call(const rc_api_request_t *request,
                                     rc_client_server_callback_t callback,
                                     void *callback_data, rc_client_t *client);
  static void RC_CCONV s_event_handler(const rc_client_event_t *event,
                                       rc_client_t *client);
  static void RC_CCONV s_log_message(const char *message,
                                     const rc_client_t *client);
  static rc_clock_t RC_CCONV s_get_time_ms(const rc_client_t *client);

  static void RC_CCONV s_login_cb(int result, const char *error_message,
                                  rc_client_t *client, void *userdata);
  static void RC_CCONV s_load_game_cb(int result, const char *error_message,
                                      rc_client_t *client, void *userdata);

  void on_login_complete(int result, const char *error_message);
  void on_load_game_complete(int result, const char *error_message);
  void on_client_event(const rc_client_event_t *event);

  struct PendingBootRetry {
    std::string url;
    std::string post_data;
    std::string content_type;
    std::string api_name;
    std::string req_user;
    std::string ach_id_str;
    std::string game_hash;
    uint64_t gen = 0;
    rc_client_server_callback_t callback = nullptr;
    void *callback_data = nullptr;
    int next_attempt = 1;
    rc_clock_t due_ms = 0;
  };

  void handle_offline_server_call(const std::string &api_name,
                                  const std::string &params,
                                  rc_client_server_callback_t callback,
                                  void *callback_data);
  void enqueue_online_server_call(std::string url, std::string post_data,
                                  std::string content_type,
                                  std::string api_name,
                                  std::string req_user,
                                  std::string ach_id_str,
                                  std::string game_hash, uint64_t gen,
                                  rc_client_server_callback_t callback,
                                  void *callback_data, int attempt);
  void step_boot_retries();
  void enter_offline_fallback();
  void step_auto_reconnect();
  bool start_reconnect_probe(bool manual);
  void begin_load_banjo_game();
  void begin_sync_queue();
  void step_sync_queue();
  void start_live_start_session_after_reconnect(const std::string &username,
                                                const std::string &token);
  void step_bg_badge_prefetch();
  void queue_all_badges_for_offline_cache();
  void refresh_offline_status_cache();

  std::string current_username() const;
  void prefetch_badge_for_achievement(const rc_client_achievement_t *ach,
                                      bool locked_variant);
  void prefetch_game_badge();
  std::string rewrite_media_url(const std::string &url) const;

  std::vector<RaAchievementEntry> build_filtered_list(int32_t filter);
  void invalidate_filtered_cache();
  const std::vector<RaAchievementEntry> &ensure_filtered_list(int32_t filter);
  void push_event(const RaUiEvent &evt);
  void enforce_casual_mode();

  rc_client_t *client_ = nullptr;
  ra::net::HttpClient http_;
  ra::storage::TokenStore token_store_;
  ra::storage::OfflineStore offline_store_;
  ra::media::BadgeCache badge_cache_;

  std::filesystem::path data_dir_;
  std::string api_host_override_;
  std::string media_host_override_;
  std::string user_agent_;

  uint8_t *active_rdram_ = nullptr;
  bool initialized_ = false;
  bool logging_in_ = false;
  bool loading_game_ = false;
  bool disconnected_ = false;
  bool encore_enabled_ = false;
  bool unofficial_enabled_ = false;
  bool debug_logging_ = false;

  bool offline_enabled_ = true;
  bool offline_active_ = false;
  bool auto_login_attempt_ = false;
  bool has_offline_cache_ = false;
  bool manual_offline_session_ = false;
  bool auto_reconnect_paused_auth_ = false;
  bool probe_is_manual_ = false;

  bool syncing_ = false;
  bool sync_request_in_flight_ = false;
  bool sync_probe_in_flight_ = false;
  bool ledger_corrupted_ = false;
  int32_t ledger_corrupted_index_ = -1;
  uint32_t pending_sync_count_ = 0;
  uint32_t sync_synced_count_ = 0;
  uint32_t sync_failed_count_ = 0;
  uint32_t sync_consecutive_net_errors_ = 0;
  uint32_t reconnect_backoff_count_ = 0;
  uint64_t sync_pace_ms_ = kDefaultSyncPaceMs;
  uint64_t reconnect_initial_ms_ = kDefaultReconnectInitialMs;
  uint64_t reconnect_max_ms_ = kDefaultReconnectMaxMs;
  uint64_t boot_retry_delay_ms_ = kDefaultBootRetryDelayMs;
  int max_boot_attempts_ = kDefaultMaxBootAttempts;
  rc_clock_t next_sync_time_ms_ = 0;
  rc_clock_t next_reconnect_probe_ms_ = 0;
  rc_clock_t last_reconnect_probe_ms_ = 0;
  std::vector<PendingBootRetry> pending_boot_retries_;

  uint64_t session_gen_ = 0;
  std::string active_username_;

  std::deque<std::pair<std::string, std::string>> bg_badge_queue_;
  rc_clock_t last_bg_badge_ms_ = 0;

  uint32_t rp_refresh_counter_ = 0;
  std::string cached_rp_;
  std::string last_error_;

  std::deque<RaUiEvent> event_queue_;
  std::vector<RaChallengeEntry> active_challenges_;
  RaProgressInfo progress_info_{};

  int32_t cached_filter_ = -1;
  bool filter_cache_valid_ = false;
  std::vector<RaAchievementEntry> cached_filtered_entries_;

  rc_client_user_game_summary_t cached_summary_{};
  bool summary_dirty_ = true;
};

} // namespace ra
