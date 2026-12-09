#pragma once

#include "badge_cache.hpp"
#include "http_client.hpp"
#include "ra_ipc.h"
#include "token_store.hpp"

#include <rc_client.h>

#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace ra {

class RaEngine {
public:
    RaEngine();
    ~RaEngine();

    RaEngine(const RaEngine&) = delete;
    RaEngine& operator=(const RaEngine&) = delete;

    // Initializes rc_client (always Casual Mode), HTTP worker pool, token store, and badge cache.
    // If api_host_override is non-empty, routes API (and badge URLs if media_host_override is set)
    // to the given host (used by tests / local mock servers).
    bool init(const std::filesystem::path& data_dir,
              const std::string& api_host_override = {},
              const std::string& media_host_override = {});
    void shutdown();

    void set_options(bool encore_mode, bool unofficial_enabled, bool debug_logging);

    // Must be called once per frame on the game thread with the active N64 rdram base pointer.
    void tick(uint8_t* rdram, bool is_paused);

    // Authentication (token-only persistence; passwords are never stored).
    void login_with_password(const std::string& username, const std::string& password);
    bool try_auto_login(const std::string& expected_username = {});
    bool has_saved_session() const;
    std::string get_saved_username() const;
    void logout();
    void reload_game();

    // Queries from MIPS mod
    RaStatusSnapshot get_status();
    bool poll_event(RaUiEvent& out_event);

    int32_t get_filtered_achievement_count(int32_t filter);
    bool get_filtered_achievement(int32_t filter, int32_t index, RaAchievementEntry& out_entry);

    bool get_challenge(int32_t index, RaChallengeEntry& out_entry);
    RaProgressInfo get_progress();

    RaBadgeFetchResult fetch_badge_rgba32(const std::string& badge_key, uint8_t* dst_rgba32);

    const std::string& user_agent() const { return user_agent_; }
    rc_client_t* raw_client() const { return client_; }

    // Defense-in-depth check exposed for tests.
    static bool contains_hardcore_param(const char* url, const char* post_data);

private:
    static uint32_t RC_CCONV s_read_memory(uint32_t address, uint8_t* buffer, uint32_t num_bytes, rc_client_t* client);
    static void RC_CCONV s_server_call(const rc_api_request_t* request,
                                       rc_client_server_callback_t callback,
                                       void* callback_data,
                                       rc_client_t* client);
    static void RC_CCONV s_event_handler(const rc_client_event_t* event, rc_client_t* client);
    static void RC_CCONV s_log_message(const char* message, const rc_client_t* client);
    static rc_clock_t RC_CCONV s_get_time_ms(const rc_client_t* client);

    static void RC_CCONV s_login_cb(int result, const char* error_message, rc_client_t* client, void* userdata);
    static void RC_CCONV s_load_game_cb(int result, const char* error_message, rc_client_t* client, void* userdata);

    void on_login_complete(int result, const char* error_message);
    void on_load_game_complete(int result, const char* error_message);
    void on_client_event(const rc_client_event_t* event);

    void begin_load_banjo_game();
    void prefetch_badge_for_achievement(const rc_client_achievement_t* ach, bool locked_variant);
    void prefetch_game_badge();
    std::string rewrite_media_url(const std::string& url) const;

    std::vector<RaAchievementEntry> build_filtered_list(int32_t filter);
    void push_event(const RaUiEvent& evt);
    void enforce_casual_mode();

    rc_client_t* client_ = nullptr;
    ra::net::HttpClient http_;
    ra::storage::TokenStore token_store_;
    ra::media::BadgeCache badge_cache_;

    std::filesystem::path data_dir_;
    std::string api_host_override_;
    std::string media_host_override_;
    std::string user_agent_;

    uint8_t* active_rdram_ = nullptr;
    bool initialized_ = false;
    bool logging_in_ = false;
    bool loading_game_ = false;
    bool disconnected_ = false;
    bool encore_enabled_ = false;
    bool unofficial_enabled_ = false;
    bool debug_logging_ = false;

    uint32_t rp_refresh_counter_ = 0;
    std::string cached_rp_;
    std::string last_error_;

    std::deque<RaUiEvent> event_queue_;
    std::vector<RaChallengeEntry> active_challenges_;
    RaProgressInfo progress_info_{};
};

} // namespace ra
