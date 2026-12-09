#include "ra_engine.hpp"
#include "platform_info.hpp"

#include <rc_consoles.h>
#include <rc_error.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ra {

namespace {

constexpr uint32_t kN64RdramSize = 0x800000u; // 8 MB (including Expansion Pak)
constexpr size_t kMaxEventQueue = 128;

void copy_cstr(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    std::strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

bool has_param_h1(const char* text) {
    if (!text) {
        return false;
    }
    std::string s(text);
    auto check_at = [&](size_t pos) {
        if (pos + 3 > s.size()) {
            return false;
        }
        if (s.compare(pos, 3, "h=1") != 0) {
            return false;
        }
        bool valid_before = (pos == 0 || s[pos - 1] == '?' || s[pos - 1] == '&');
        bool valid_after = (pos + 3 == s.size() || s[pos + 3] == '&');
        return valid_before && valid_after;
    };
    size_t pos = s.find("h=1");
    while (pos != std::string::npos) {
        if (check_at(pos)) {
            return true;
        }
        pos = s.find("h=1", pos + 3);
    }
    return false;
}

std::string make_ach_badge_key(const rc_client_achievement_t* ach, bool locked) {
    if (!ach || ach->badge_name[0] == '\0') {
        return {};
    }
    std::string key = std::string("a_") + ach->badge_name;
    if (locked) {
        key += "_lock";
    }
    return key;
}

std::string make_game_badge_key(const rc_client_game_t* game) {
    if (!game || !game->badge_name || game->badge_name[0] == '\0') {
        return {};
    }
    return std::string("g_") + game->badge_name;
}

} // namespace

RaEngine::RaEngine() = default;

RaEngine::~RaEngine() {
    shutdown();
}

bool RaEngine::contains_hardcore_param(const char* url, const char* post_data) {
    return has_param_h1(url) || has_param_h1(post_data);
}

bool RaEngine::init(const std::filesystem::path& data_dir,
                    const std::string& api_host_override,
                    const std::string& media_host_override) {
    if (initialized_) {
        return true;
    }

    data_dir_ = data_dir;
    api_host_override_ = api_host_override;
    media_host_override_ = media_host_override;

    token_store_.set_data_dir(data_dir_ / "retroachievements");

    client_ = rc_client_create(s_read_memory, s_server_call);
    if (!client_) {
        last_error_ = "Failed to initialize rcheevos client.";
        return false;
    }

    rc_client_set_userdata(client_, this);
    rc_client_set_get_time_millisecs_function(client_, s_get_time_ms);
    rc_client_set_event_handler(client_, s_event_handler);

    // Strictly Casual Mode only — never allow hardcore unlocks or background reads.
    enforce_casual_mode();
    rc_client_set_allow_background_memory_reads(client_, 0);
    rc_client_enable_logging(client_, RC_CLIENT_LOG_LEVEL_WARN, s_log_message);

    if (!api_host_override_.empty()) {
        rc_client_set_host(client_, api_host_override_.c_str());
    }

    user_agent_ = ra::platform::build_user_agent(client_);
    http_.start(user_agent_);
    badge_cache_.configure(data_dir_ / "retroachievements" / "badges", &http_);

    initialized_ = true;
    return true;
}

void RaEngine::shutdown() {
    if (!initialized_) {
        return;
    }
    http_.stop();
    if (client_) {
        rc_client_unload_game(client_);
        rc_client_destroy(client_);
        client_ = nullptr;
    }
    badge_cache_.clear_memory();
    event_queue_.clear();
    active_challenges_.clear();
    progress_info_ = {};
    cached_rp_.clear();
    active_rdram_ = nullptr;
    initialized_ = false;
}

void RaEngine::enforce_casual_mode() {
    if (client_) {
        rc_client_set_hardcore_enabled(client_, 0);
    }
}

void RaEngine::set_options(bool encore_mode, bool unofficial_enabled, bool debug_logging) {
    encore_enabled_ = encore_mode;
    unofficial_enabled_ = unofficial_enabled;
    debug_logging_ = debug_logging;

    if (!client_) {
        return;
    }
    enforce_casual_mode();
    rc_client_set_encore_mode_enabled(client_, encore_mode ? 1 : 0);
    rc_client_set_unofficial_enabled(client_, unofficial_enabled ? 1 : 0);
    rc_client_enable_logging(
        client_,
        debug_logging ? RC_CLIENT_LOG_LEVEL_VERBOSE : RC_CLIENT_LOG_LEVEL_WARN,
        s_log_message);
}

void RaEngine::tick(uint8_t* rdram, bool is_paused) {
    if (!initialized_ || !client_) {
        return;
    }

    // Drain async HTTP completions onto the game thread before running frame evaluation.
    http_.drain_completions();
    enforce_casual_mode();

    active_rdram_ = rdram;
    if (rdram && !is_paused && rc_client_is_game_loaded(client_)) {
        rc_client_do_frame(client_);

        if ((rp_refresh_counter_++ % 60u) == 0u) {
            char buf[RA_MAX_RP_LEN] = {};
            rc_client_get_rich_presence_message(client_, buf, sizeof(buf));
            cached_rp_ = buf;
        }
    } else {
        rc_client_idle(client_);
    }
    active_rdram_ = nullptr;
}

void RaEngine::login_with_password(const std::string& username, const std::string& password) {
    if (!initialized_ || !client_ || logging_in_) {
        return;
    }
    if (username.empty() || password.empty()) {
        last_error_ = "Please enter both username and password.";
        RaUiEvent evt{};
        evt.type = RA_EVT_LOGIN_FAIL;
        copy_cstr(evt.title, sizeof(evt.title), "Sign In Failed");
        copy_cstr(evt.description, sizeof(evt.description), last_error_.c_str());
        push_event(evt);
        return;
    }

    enforce_casual_mode();
    logging_in_ = true;
    last_error_.clear();
    rc_client_begin_login_with_password(client_, username.c_str(), password.c_str(), s_login_cb, this);
}

bool RaEngine::try_auto_login(const std::string& expected_username) {
    if (!initialized_ || !client_ || logging_in_) {
        return false;
    }
    ra::storage::SavedSession session;
    if (!token_store_.load(session)) {
        return false;
    }
    if (!expected_username.empty() && expected_username != session.username) {
        return false;
    }

    enforce_casual_mode();
    logging_in_ = true;
    last_error_.clear();
    rc_client_begin_login_with_token(
        client_, session.username.c_str(), session.token.c_str(), s_login_cb, this);
    return true;
}

bool RaEngine::has_saved_session() const {
    return token_store_.has_session();
}

std::string RaEngine::get_saved_username() const {
    ra::storage::SavedSession session;
    if (token_store_.load(session)) {
        return session.username;
    }
    return {};
}

void RaEngine::logout() {
    if (!initialized_ || !client_) {
        return;
    }
    rc_client_unload_game(client_);
    rc_client_logout(client_);
    token_store_.clear();
    active_challenges_.clear();
    progress_info_ = {};
    cached_rp_.clear();
    loading_game_ = false;
    logging_in_ = false;
    disconnected_ = false;
    last_error_.clear();

    RaUiEvent evt{};
    evt.type = RA_EVT_LOGGED_OUT;
    copy_cstr(evt.title, sizeof(evt.title), "Signed Out");
    copy_cstr(evt.description, sizeof(evt.description), "RetroAchievements session cleared.");
    push_event(evt);
}

void RaEngine::reload_game() {
    if (!initialized_ || !client_) {
        return;
    }
    const rc_client_user_t* user = rc_client_get_user_info(client_);
    if (!user) {
        return;
    }
    rc_client_unload_game(client_);
    active_challenges_.clear();
    progress_info_ = {};
    cached_rp_.clear();
    begin_load_banjo_game();
}

void RaEngine::begin_load_banjo_game() {
    if (!client_ || loading_game_) {
        return;
    }
    enforce_casual_mode();
    loading_game_ = true;
    rc_client_begin_load_game(client_, RA_BK_US_REV0_HASH, s_load_game_cb, this);
}

void RaEngine::on_login_complete(int result, const char* error_message) {
    logging_in_ = false;
    enforce_casual_mode();

    if (result == RC_OK) {
        const rc_client_user_t* user = rc_client_get_user_info(client_);
        if (user && user->username && user->token) {
            token_store_.save(user->username, user->token);
        }
        last_error_.clear();

        RaUiEvent evt{};
        evt.type = RA_EVT_LOGIN_OK;
        copy_cstr(evt.title, sizeof(evt.title), "Signed In (Casual Mode)");
        if (user && user->display_name) {
            copy_cstr(evt.description, sizeof(evt.description), user->display_name);
        }
        push_event(evt);

        begin_load_banjo_game();
    } else {
        last_error_ = (error_message && error_message[0]) ? error_message : rc_error_str(result);
        // If token login failed due to invalid credentials/expired token, clear bad token.
        if (result == RC_LOGIN_REQUIRED || result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN) {
            token_store_.clear();
        }
        RaUiEvent evt{};
        evt.type = RA_EVT_LOGIN_FAIL;
        copy_cstr(evt.title, sizeof(evt.title), "RetroAchievements Sign-In Failed");
        copy_cstr(evt.description, sizeof(evt.description), last_error_.c_str());
        push_event(evt);
    }
}

void RaEngine::on_load_game_complete(int result, const char* error_message) {
    loading_game_ = false;
    enforce_casual_mode();

    if (result == RC_OK && rc_client_is_game_loaded(client_)) {
        const rc_client_game_t* game = rc_client_get_game_info(client_);
        rc_client_user_game_summary_t summary{};
        rc_client_get_user_game_summary(client_, &summary);

        prefetch_game_badge();

        // Prefetch first page of achievement badges right away so the overlay opens snappy.
        auto first_page = build_filtered_list(RA_FILTER_ALL);
        size_t prefetch_limit = std::min<size_t>(first_page.size(), 16);
        for (size_t i = 0; i < prefetch_limit; ++i) {
            const rc_client_achievement_t* ach = rc_client_get_achievement_info(client_, first_page[i].id);
            if (ach) {
                prefetch_badge_for_achievement(ach, first_page[i].unlocked == 0);
            }
        }

        char rp_buf[RA_MAX_RP_LEN] = {};
        rc_client_get_rich_presence_message(client_, rp_buf, sizeof(rp_buf));
        cached_rp_ = rp_buf;

        RaUiEvent evt{};
        evt.type = RA_EVT_GAME_LOADED;
        evt.id = game ? game->id : RA_BK_GAME_ID;
        evt.unlocked_count = summary.num_unlocked_achievements;
        evt.total_count = summary.num_core_achievements;
        evt.points = summary.points_core;
        copy_cstr(evt.title, sizeof(evt.title), game && game->title ? game->title : "Banjo-Kazooie");
        char desc[RA_MAX_DESC_LEN] = {};
        std::snprintf(desc, sizeof(desc),
                      "Casual Mode • %u of %u achievements unlocked (%u/%u pts)",
                      summary.num_unlocked_achievements,
                      summary.num_core_achievements,
                      summary.points_unlocked,
                      summary.points_core);
        copy_cstr(evt.description, sizeof(evt.description), desc);
        std::string gkey = make_game_badge_key(game);
        copy_cstr(evt.badge_key, sizeof(evt.badge_key), gkey.c_str());
        push_event(evt);
    } else {
        last_error_ = (error_message && error_message[0]) ? error_message : rc_error_str(result);
        RaUiEvent evt{};
        evt.type = RA_EVT_SERVER_ERROR;
        copy_cstr(evt.title, sizeof(evt.title), "Failed to Load Achievement Set");
        copy_cstr(evt.description, sizeof(evt.description), last_error_.c_str());
        push_event(evt);
    }
}

void RaEngine::on_client_event(const rc_client_event_t* event) {
    if (!event) {
        return;
    }

    switch (event->type) {
        case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED: {
            if (!event->achievement) {
                break;
            }
            const rc_client_achievement_t* ach = event->achievement;
            prefetch_badge_for_achievement(ach, false);

            rc_client_user_game_summary_t summary{};
            rc_client_get_user_game_summary(client_, &summary);

            RaUiEvent evt{};
            evt.type = RA_EVT_ACHIEVEMENT_UNLOCKED;
            evt.id = ach->id;
            evt.points = ach->points;
            evt.category = ach->category;
            evt.ach_type = ach->type;
            evt.rarity_x100 = static_cast<int32_t>(std::lround(ach->rarity * 100.0f));
            evt.unlocked_count = summary.num_unlocked_achievements;
            evt.total_count = summary.num_core_achievements;
            copy_cstr(evt.title, sizeof(evt.title), ach->title);
            copy_cstr(evt.description, sizeof(evt.description), ach->description);
            std::string key = make_ach_badge_key(ach, false);
            copy_cstr(evt.badge_key, sizeof(evt.badge_key), key.c_str());
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_GAME_COMPLETED: {
            const rc_client_game_t* game = rc_client_get_game_info(client_);
            prefetch_game_badge();

            RaUiEvent evt{};
            evt.type = RA_EVT_GAME_COMPLETED;
            evt.id = game ? game->id : RA_BK_GAME_ID;
            copy_cstr(evt.title, sizeof(evt.title), "Set Completed! (Casual)");
            copy_cstr(evt.description, sizeof(evt.description),
                      game && game->title ? game->title : "All Banjo-Kazooie achievements earned!");
            std::string gkey = make_game_badge_key(game);
            copy_cstr(evt.badge_key, sizeof(evt.badge_key), gkey.c_str());
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_SUBSET_COMPLETED: {
            const rc_client_subset_t* sub = event->subset;
            RaUiEvent evt{};
            evt.type = RA_EVT_SUBSET_COMPLETED;
            evt.id = sub ? sub->id : 0;
            copy_cstr(evt.title, sizeof(evt.title), "Subset Completed! (Casual)");
            copy_cstr(evt.description, sizeof(evt.description),
                      sub && sub->title ? sub->title : "All subset achievements earned!");
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW: {
            if (!event->achievement) {
                break;
            }
            const rc_client_achievement_t* ach = event->achievement;
            prefetch_badge_for_achievement(ach, false);
            std::string key = make_ach_badge_key(ach, false);

            auto it = std::find_if(active_challenges_.begin(), active_challenges_.end(),
                                   [&](const RaChallengeEntry& e) { return e.id == ach->id; });
            if (it == active_challenges_.end()) {
                RaChallengeEntry entry{};
                entry.id = ach->id;
                copy_cstr(entry.title, sizeof(entry.title), ach->title);
                copy_cstr(entry.badge_key, sizeof(entry.badge_key), key.c_str());
                active_challenges_.push_back(entry);
            }

            RaUiEvent evt{};
            evt.type = RA_EVT_CHALLENGE_SHOW;
            evt.id = ach->id;
            copy_cstr(evt.title, sizeof(evt.title), ach->title);
            copy_cstr(evt.badge_key, sizeof(evt.badge_key), key.c_str());
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE: {
            if (!event->achievement) {
                break;
            }
            uint32_t target_id = event->achievement->id;
            active_challenges_.erase(
                std::remove_if(active_challenges_.begin(), active_challenges_.end(),
                               [&](const RaChallengeEntry& e) { return e.id == target_id; }),
                active_challenges_.end());

            RaUiEvent evt{};
            evt.type = RA_EVT_CHALLENGE_HIDE;
            evt.id = target_id;
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE: {
            if (!event->achievement) {
                break;
            }
            const rc_client_achievement_t* ach = event->achievement;
            prefetch_badge_for_achievement(ach, false);
            std::string key = make_ach_badge_key(ach, false);

            progress_info_.active = 1;
            progress_info_.id = ach->id;
            progress_info_.percent_x100 = static_cast<int32_t>(std::lround(ach->measured_percent * 100.0f));
            copy_cstr(progress_info_.title, sizeof(progress_info_.title), ach->title);
            copy_cstr(progress_info_.progress_text, sizeof(progress_info_.progress_text), ach->measured_progress);
            copy_cstr(progress_info_.badge_key, sizeof(progress_info_.badge_key), key.c_str());

            RaUiEvent evt{};
            evt.type = (event->type == RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW)
                           ? RA_EVT_PROGRESS_SHOW
                           : RA_EVT_PROGRESS_UPDATE;
            evt.id = ach->id;
            evt.percent_x100 = progress_info_.percent_x100;
            copy_cstr(evt.title, sizeof(evt.title), ach->title);
            copy_cstr(evt.progress_text, sizeof(evt.progress_text), ach->measured_progress);
            copy_cstr(evt.badge_key, sizeof(evt.badge_key), key.c_str());
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE: {
            progress_info_ = {};
            RaUiEvent evt{};
            evt.type = RA_EVT_PROGRESS_HIDE;
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_DISCONNECTED: {
            disconnected_ = true;
            RaUiEvent evt{};
            evt.type = RA_EVT_DISCONNECTED;
            copy_cstr(evt.title, sizeof(evt.title), "Connection Interrupted");
            copy_cstr(evt.description, sizeof(evt.description),
                      "Unlock pending — will retry automatically.");
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_RECONNECTED: {
            disconnected_ = false;
            RaUiEvent evt{};
            evt.type = RA_EVT_RECONNECTED;
            copy_cstr(evt.title, sizeof(evt.title), "Reconnected");
            copy_cstr(evt.description, sizeof(evt.description),
                      "All pending casual unlocks synced.");
            push_event(evt);
            break;
        }

        case RC_CLIENT_EVENT_SERVER_ERROR: {
            const char* msg = (event->server_error && event->server_error->error_message)
                                  ? event->server_error->error_message
                                  : "RetroAchievements server error.";
            last_error_ = msg;
            RaUiEvent evt{};
            evt.type = RA_EVT_SERVER_ERROR;
            evt.id = event->server_error ? event->server_error->related_id : 0;
            copy_cstr(evt.title, sizeof(evt.title), "RetroAchievements Error");
            copy_cstr(evt.description, sizeof(evt.description), msg);
            push_event(evt);
            break;
        }

        default:
            break;
    }
}

std::string RaEngine::rewrite_media_url(const std::string& url) const {
    if (media_host_override_.empty() || url.empty()) {
        return url;
    }
    const std::string prefixes[] = {
        "https://media.retroachievements.org",
        "http://media.retroachievements.org"
    };
    for (const auto& p : prefixes) {
        if (url.rfind(p, 0) == 0) {
            std::string base = media_host_override_;
            if (base.find("://") == std::string::npos) {
                base = "http://" + base;
            }
            if (!base.empty() && base.back() == '/') {
                base.pop_back();
            }
            return base + url.substr(p.size());
        }
    }
    return url;
}

void RaEngine::prefetch_badge_for_achievement(const rc_client_achievement_t* ach, bool locked_variant) {
    if (!ach) {
        return;
    }
    std::string key = make_ach_badge_key(ach, locked_variant);
    if (key.empty()) {
        return;
    }
    std::string url;
    const char* raw_url = locked_variant ? ach->badge_locked_url : ach->badge_url;
    if (raw_url && raw_url[0]) {
        url = raw_url;
    } else {
        char buf[256] = {};
        int state = locked_variant ? RC_CLIENT_ACHIEVEMENT_STATE_INACTIVE : RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED;
        if (rc_client_achievement_get_image_url(ach, state, buf, sizeof(buf)) == RC_OK) {
            url = buf;
        }
    }
    badge_cache_.request_badge(key, rewrite_media_url(url));
}

void RaEngine::prefetch_game_badge() {
    if (!client_) {
        return;
    }
    const rc_client_game_t* game = rc_client_get_game_info(client_);
    if (!game) {
        return;
    }
    std::string key = make_game_badge_key(game);
    if (key.empty()) {
        return;
    }
    std::string url;
    if (game->badge_url && game->badge_url[0]) {
        url = game->badge_url;
    } else {
        char buf[256] = {};
        if (rc_client_game_get_image_url(game, buf, sizeof(buf)) == RC_OK) {
            url = buf;
        }
    }
    badge_cache_.request_badge(key, rewrite_media_url(url));
}

void RaEngine::push_event(const RaUiEvent& evt) {
    if (event_queue_.size() >= kMaxEventQueue) {
        event_queue_.pop_front();
    }
    event_queue_.push_back(evt);
}

RaStatusSnapshot RaEngine::get_status() {
    RaStatusSnapshot snap{};
    snap.logging_in = logging_in_ ? 1 : 0;
    snap.loading_game = loading_game_ ? 1 : 0;
    snap.disconnected = disconnected_ ? 1 : 0;
    snap.hardcore_enabled = 0; // Always Casual Mode
    snap.encore_enabled = encore_enabled_ ? 1 : 0;
    snap.unofficial_enabled = unofficial_enabled_ ? 1 : 0;
    snap.pending_events = static_cast<int32_t>(event_queue_.size());
    snap.active_challenge_count = static_cast<int32_t>(active_challenges_.size());
    snap.progress_active = progress_info_.active;

    copy_cstr(snap.user_agent, sizeof(snap.user_agent), user_agent_.c_str());
    copy_cstr(snap.last_error, sizeof(snap.last_error), last_error_.c_str());

    if (!client_) {
        return snap;
    }

    const rc_client_user_t* user = rc_client_get_user_info(client_);
    if (user) {
        snap.logged_in = 1;
        snap.user_score_softcore = user->score_softcore;
        copy_cstr(snap.username, sizeof(snap.username),
                  (user->display_name && user->display_name[0]) ? user->display_name : user->username);
    }

    if (rc_client_is_game_loaded(client_)) {
        snap.game_loaded = 1;
        const rc_client_game_t* game = rc_client_get_game_info(client_);
        if (game) {
            snap.game_id = game->id;
            copy_cstr(snap.game_title, sizeof(snap.game_title), game->title);
            std::string gkey = make_game_badge_key(game);
            copy_cstr(snap.game_badge_key, sizeof(snap.game_badge_key), gkey.c_str());
        }
        rc_client_user_game_summary_t summary{};
        rc_client_get_user_game_summary(client_, &summary);
        snap.num_core = summary.num_core_achievements;
        snap.num_unlocked = summary.num_unlocked_achievements;
        snap.points_core = summary.points_core;
        snap.points_unlocked = summary.points_unlocked;
        snap.is_beaten = (summary.beaten_time != 0) ? 1 : 0;
        snap.is_completed = (summary.completed_time != 0) ? 1 : 0;
        copy_cstr(snap.rich_presence, sizeof(snap.rich_presence), cached_rp_.c_str());
    } else {
        snap.game_id = RA_BK_GAME_ID;
        copy_cstr(snap.game_title, sizeof(snap.game_title), "Banjo-Kazooie");
    }

    return snap;
}

bool RaEngine::poll_event(RaUiEvent& out_event) {
    if (event_queue_.empty()) {
        out_event = {};
        return false;
    }
    out_event = event_queue_.front();
    event_queue_.pop_front();
    return true;
}

std::vector<RaAchievementEntry> RaEngine::build_filtered_list(int32_t filter) {
    std::vector<RaAchievementEntry> entries;
    if (!client_ || !rc_client_is_game_loaded(client_)) {
        return entries;
    }

    int category = unofficial_enabled_
                       ? RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL
                       : RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE;
    rc_client_achievement_list_t* list = rc_client_create_achievement_list(
        client_, category, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    if (!list) {
        return entries;
    }

    for (uint32_t b = 0; b < list->num_buckets; ++b) {
        const rc_client_achievement_bucket_t& bucket = list->buckets[b];
        for (uint32_t i = 0; i < bucket.num_achievements; ++i) {
            const rc_client_achievement_t* ach = bucket.achievements[i];
            if (!ach) {
                continue;
            }
            const bool is_unlocked = (ach->unlocked != RC_CLIENT_ACHIEVEMENT_UNLOCKED_NONE);
            const bool is_active = (ach->state == RC_CLIENT_ACHIEVEMENT_STATE_ACTIVE);
            bool include = false;
            switch (filter) {
                case RA_FILTER_LOCKED:
                    include = !is_unlocked;
                    break;
                case RA_FILTER_UNLOCKED:
                    include = is_unlocked;
                    break;
                case RA_FILTER_ACTIVE:
                    include = is_active && !is_unlocked;
                    break;
                case RA_FILTER_MISSABLE:
                    include = (ach->type == RC_CLIENT_ACHIEVEMENT_TYPE_MISSABLE);
                    break;
                case RA_FILTER_PROGRESSION:
                    include = (ach->type == RC_CLIENT_ACHIEVEMENT_TYPE_PROGRESSION ||
                               ach->type == RC_CLIENT_ACHIEVEMENT_TYPE_WIN);
                    break;
                case RA_FILTER_ALL:
                default:
                    include = true;
                    break;
            }
            if (!include) {
                continue;
            }

            RaAchievementEntry e{};
            e.id = ach->id;
            e.points = ach->points;
            e.state = ach->state;
            e.category = ach->category;
            e.ach_type = ach->type;
            e.unlocked = is_unlocked ? 1 : 0;
            e.rarity_x100 = static_cast<int32_t>(std::lround(ach->rarity * 100.0f));
            e.percent_x100 = static_cast<int32_t>(std::lround(ach->measured_percent * 100.0f));
            e.unlock_time_lo = static_cast<uint32_t>(ach->unlock_time);
            copy_cstr(e.title, sizeof(e.title), ach->title);
            copy_cstr(e.description, sizeof(e.description), ach->description);
            copy_cstr(e.measured_progress, sizeof(e.measured_progress), ach->measured_progress);
            std::string bkey = make_ach_badge_key(ach, false);
            std::string lkey = make_ach_badge_key(ach, true);
            copy_cstr(e.badge_key, sizeof(e.badge_key), bkey.c_str());
            copy_cstr(e.badge_locked_key, sizeof(e.badge_locked_key), lkey.c_str());
            entries.push_back(e);
        }
    }

    rc_client_destroy_achievement_list(list);
    return entries;
}

int32_t RaEngine::get_filtered_achievement_count(int32_t filter) {
    return static_cast<int32_t>(build_filtered_list(filter).size());
}

bool RaEngine::get_filtered_achievement(int32_t filter, int32_t index, RaAchievementEntry& out_entry) {
    if (index < 0) {
        return false;
    }
    auto entries = build_filtered_list(filter);
    if (static_cast<size_t>(index) >= entries.size()) {
        return false;
    }
    out_entry = entries[static_cast<size_t>(index)];

    if (client_) {
        const rc_client_achievement_t* ach = rc_client_get_achievement_info(client_, out_entry.id);
        if (ach) {
            prefetch_badge_for_achievement(ach, out_entry.unlocked == 0);
        }
    }
    return true;
}

bool RaEngine::get_challenge(int32_t index, RaChallengeEntry& out_entry) {
    if (index < 0 || static_cast<size_t>(index) >= active_challenges_.size()) {
        return false;
    }
    out_entry = active_challenges_[static_cast<size_t>(index)];
    return true;
}

RaProgressInfo RaEngine::get_progress() {
    return progress_info_;
}

RaBadgeFetchResult RaEngine::fetch_badge_rgba32(const std::string& badge_key, uint8_t* dst_rgba32) {
    return badge_cache_.try_copy_rgba32(badge_key, dst_rgba32);
}

uint32_t RC_CCONV RaEngine::s_read_memory(uint32_t address, uint8_t* buffer, uint32_t num_bytes, rc_client_t* client) {
    auto* self = static_cast<RaEngine*>(rc_client_get_userdata(client));
    if (!self || !self->active_rdram_ || !buffer || num_bytes == 0) {
        return 0;
    }
    if (address >= kN64RdramSize || num_bytes > kN64RdramSize - address) {
        return 0;
    }
    // Direct word-swapped RDRAM copy matching Mupen64Plus/RetroArch layout expected by N64 RA sets.
    std::memcpy(buffer, self->active_rdram_ + address, num_bytes);
    return num_bytes;
}

void RC_CCONV RaEngine::s_server_call(const rc_api_request_t* request,
                                      rc_client_server_callback_t callback,
                                      void* callback_data,
                                      rc_client_t* client) {
    auto* self = static_cast<RaEngine*>(rc_client_get_userdata(client));
    if (!self || !request || !request->url) {
        if (callback) {
            rc_api_server_response_t resp{};
            resp.http_status_code = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
            callback(&resp, callback_data);
        }
        return;
    }

    // Casual Mode enforcement guard: refuse any request attempting hardcore mode (h=1).
    if (rc_client_get_hardcore_enabled(client) != 0 ||
        contains_hardcore_param(request->url, request->post_data)) {
        if (callback) {
            static constexpr const char kBlockedMsg[] =
                "{\"Success\":false,\"Error\":\"Hardcore requests are disabled (Casual Mode only).\"}";
            rc_api_server_response_t resp{};
            resp.http_status_code = 403;
            resp.body = kBlockedMsg;
            resp.body_length = sizeof(kBlockedMsg) - 1;
            callback(&resp, callback_data);
        }
        return;
    }

    std::string url = request->url;
    std::string post_data = request->post_data ? request->post_data : "";
    std::string content_type = request->content_type ? request->content_type : "";

    self->http_.enqueue(
        std::move(url),
        std::move(post_data),
        std::move(content_type),
        [callback, callback_data](const ra::net::HttpResponse& http_resp) {
            if (!callback) {
                return;
            }
            rc_api_server_response_t api_resp{};
            api_resp.body = http_resp.body.data();
            api_resp.body_length = http_resp.body.size();
            api_resp.http_status_code = (http_resp.status_code < 0)
                                            ? RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR
                                            : http_resp.status_code;
            callback(&api_resp, callback_data);
        });
}

void RC_CCONV RaEngine::s_event_handler(const rc_client_event_t* event, rc_client_t* client) {
    auto* self = static_cast<RaEngine*>(rc_client_get_userdata(client));
    if (self) {
        self->on_client_event(event);
    }
}

void RC_CCONV RaEngine::s_log_message(const char* message, const rc_client_t* client) {
    (void)client;
    if (message) {
        std::fprintf(stderr, "[BanjoRecompRA] %s\n", message);
    }
}

rc_clock_t RC_CCONV RaEngine::s_get_time_ms(const rc_client_t* client) {
    (void)client;
    using namespace std::chrono;
    return static_cast<rc_clock_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void RC_CCONV RaEngine::s_login_cb(int result, const char* error_message, rc_client_t* client, void* userdata) {
    (void)client;
    auto* self = static_cast<RaEngine*>(userdata);
    if (self) {
        self->on_login_complete(result, error_message);
    }
}

void RC_CCONV RaEngine::s_load_game_cb(int result, const char* error_message, rc_client_t* client, void* userdata) {
    (void)client;
    auto* self = static_cast<RaEngine*>(userdata);
    if (self) {
        self->on_load_game_complete(result, error_message);
    }
}

} // namespace ra
