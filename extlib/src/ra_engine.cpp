#include "ra_engine.hpp"
#include "platform_info.hpp"

#include <rc_api_runtime.h>
#include <rc_api_user.h>
#include <rc_consoles.h>
#include <rc_error.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ra {

namespace {

constexpr uint32_t kN64RdramSize = 0x800000u; // 8 MB (including Expansion Pak)
constexpr size_t kMaxEventQueue = 128;
constexpr uint64_t kBgBadgeIntervalMs = 250;

void copy_cstr(char *dst, size_t cap, const char *src) {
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

uint64_t epoch_seconds_now() {
  using namespace std::chrono;
  auto secs =
      duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
  return secs > 0 ? static_cast<uint64_t>(secs) : 0ULL;
}

bool has_param_h1(const char *text) {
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

std::string combine_request_params(const rc_api_request_t *request) {
  std::string out;
  if (request && request->url) {
    const char *q = std::strchr(request->url, '?');
    if (q && q[1] != '\0') {
      out = q + 1;
    }
  }
  if (request && request->post_data && request->post_data[0] != '\0') {
    if (!out.empty()) {
      out.push_back('&');
    }
    out += request->post_data;
  }
  return out;
}

std::string url_decode(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  auto hex_val = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '+') {
      out.push_back(' ');
    } else if (in[i] == '%' && i + 2 < in.size()) {
      int hi = hex_val(in[i + 1]);
      int lo = hex_val(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
      out.push_back(in[i]);
    } else {
      out.push_back(in[i]);
    }
  }
  return out;
}

std::string extract_form_param(const std::string &params,
                               const std::string &key) {
  size_t pos = 0;
  while (pos < params.size()) {
    size_t amp = params.find('&', pos);
    if (amp == std::string::npos) {
      amp = params.size();
    }
    size_t eq = params.find('=', pos);
    if (eq != std::string::npos && eq < amp) {
      if (params.compare(pos, eq - pos, key) == 0) {
        return url_decode(params.substr(eq + 1, amp - (eq + 1)));
      }
    }
    pos = amp + 1;
  }
  return {};
}

bool contains_case_insensitive(const char *haystack, const char *needle) {
  if (!haystack || !needle || !needle[0]) {
    return false;
  }
  std::string h(haystack);
  std::string n(needle);
  for (char &c : h)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  for (char &c : n)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return h.find(n) != std::string::npos;
}

bool is_auth_error_message(const char *msg) {
  return contains_case_insensitive(msg, "invalid") ||
         contains_case_insensitive(msg, "expired") ||
         contains_case_insensitive(msg, "credentials") ||
         contains_case_insensitive(msg, "login");
}

std::string make_ach_badge_key(const rc_client_achievement_t *ach,
                               bool locked) {
  if (!ach || ach->badge_name[0] == '\0') {
    return {};
  }
  std::string key = std::string("a_") + ach->badge_name;
  if (locked) {
    key += "_lock";
  }
  return key;
}

std::string make_game_badge_key(const rc_client_game_t *game) {
  if (!game || !game->badge_name || game->badge_name[0] == '\0') {
    return {};
  }
  return std::string("g_") + game->badge_name;
}

} // namespace

RaEngine::RaEngine() = default;

RaEngine::~RaEngine() { shutdown(); }

bool RaEngine::contains_hardcore_param(const char *url, const char *post_data) {
  return has_param_h1(url) || has_param_h1(post_data);
}

bool RaEngine::init(const std::filesystem::path &data_dir,
                    const std::string &api_host_override,
                    const std::string &media_host_override) {
  if (initialized_) {
    return true;
  }

  data_dir_ = data_dir;
  api_host_override_ = api_host_override;
  media_host_override_ = media_host_override;

  token_store_.set_data_dir(data_dir_ / "retroachievements");
  offline_store_.set_data_dir(data_dir_ / "retroachievements" / "offline");

  if (!api_host_override_.empty()) {
    if (const char *env_pace = std::getenv("BANJO_RA_TEST_SYNC_PACE_MS")) {
      char *endp = nullptr;
      unsigned long long parsed = std::strtoull(env_pace, &endp, 10);
      if (endp != env_pace) {
        sync_pace_ms_ = static_cast<uint64_t>(parsed);
      }
    }
  }

  client_ = rc_client_create(s_read_memory, s_server_call);
  if (!client_) {
    last_error_ = "Failed to initialize rcheevos client.";
    return false;
  }

  rc_client_set_userdata(client_, this);
  rc_client_set_get_time_millisecs_function(client_, s_get_time_ms);
  rc_client_set_event_handler(client_, s_event_handler);

  // Strictly Casual Mode only — never allow hardcore unlocks or background
  // reads.
  enforce_casual_mode();
  rc_client_set_allow_background_memory_reads(client_, 0);
  rc_client_enable_logging(client_, RC_CLIENT_LOG_LEVEL_WARN, s_log_message);

  if (!api_host_override_.empty()) {
    rc_client_set_host(client_, api_host_override_.c_str());
  }

  user_agent_ = ra::platform::build_user_agent(client_);
  http_.start(user_agent_);
  badge_cache_.configure(data_dir_ / "retroachievements" / "badges", &http_);

  refresh_offline_status_cache();
  invalidate_filtered_cache();
  summary_dirty_ = true;
  initialized_ = true;
  return true;
}

void RaEngine::shutdown() {
  if (!initialized_) {
    return;
  }
  ++session_gen_;
  http_.stop();
  if (client_) {
    rc_client_unload_game(client_);
    rc_client_destroy(client_);
    client_ = nullptr;
  }
  badge_cache_.clear_memory();
  bg_badge_queue_.clear();
  pending_boot_retries_.clear();
  event_queue_.clear();
  active_challenges_.clear();
  progress_info_ = {};
  cached_rp_.clear();
  invalidate_filtered_cache();
  cached_summary_ = {};
  summary_dirty_ = true;
  active_rdram_ = nullptr;
  active_username_.clear();
  logging_in_ = false;
  loading_game_ = false;
  disconnected_ = false;
  offline_active_ = false;
  auto_login_attempt_ = false;
  manual_offline_session_ = false;
  auto_reconnect_paused_auth_ = false;
  probe_is_manual_ = false;
  reconnect_backoff_count_ = 0;
  next_reconnect_probe_ms_ = 0;
  last_reconnect_probe_ms_ = 0;
  syncing_ = false;
  sync_request_in_flight_ = false;
  sync_probe_in_flight_ = false;
  initialized_ = false;
}

void RaEngine::enforce_casual_mode() {
  if (client_) {
    rc_client_set_hardcore_enabled(client_, 0);
  }
}

void RaEngine::set_options(bool encore_mode, bool unofficial_enabled,
                           bool debug_logging, bool offline_enabled) {
  const bool list_affecting_changed =
      (encore_enabled_ != encore_mode) ||
      (unofficial_enabled_ != unofficial_enabled);
  encore_enabled_ = encore_mode;
  unofficial_enabled_ = unofficial_enabled;
  debug_logging_ = debug_logging;
  offline_enabled_ = offline_enabled;

  if (!client_) {
    return;
  }
  enforce_casual_mode();
  rc_client_set_encore_mode_enabled(client_, encore_mode ? 1 : 0);
  rc_client_set_unofficial_enabled(client_, unofficial_enabled ? 1 : 0);
  rc_client_enable_logging(client_,
                           debug_logging ? RC_CLIENT_LOG_LEVEL_VERBOSE
                                         : RC_CLIENT_LOG_LEVEL_WARN,
                           s_log_message);
  if (list_affecting_changed) {
    invalidate_filtered_cache();
    summary_dirty_ = true;
  }
}

void RaEngine::set_sync_pace_ms(uint64_t pace_ms) { sync_pace_ms_ = pace_ms; }

void RaEngine::set_auto_reconnect_intervals_ms(uint64_t initial_ms,
                                               uint64_t max_ms) {
  reconnect_initial_ms_ = initial_ms > 0 ? initial_ms : 1;
  reconnect_max_ms_ = std::max(reconnect_initial_ms_, max_ms);
}

void RaEngine::set_boot_retry_config(int max_attempts, uint64_t delay_ms) {
  max_boot_attempts_ = std::max(1, max_attempts);
  boot_retry_delay_ms_ = delay_ms;
}

std::string RaEngine::current_username() const {
  if (client_) {
    const rc_client_user_t *user = rc_client_get_user_info(client_);
    if (user && user->username && user->username[0]) {
      return user->username;
    }
  }
  if (!active_username_.empty()) {
    return active_username_;
  }
  ra::storage::SavedSession session;
  if (token_store_.load(session)) {
    return session.username;
  }
  return {};
}

void RaEngine::refresh_offline_status_cache() {
  std::string user = current_username();
  if (user.empty()) {
    has_offline_cache_ = false;
    pending_sync_count_ = 0;
    ledger_corrupted_ = false;
    ledger_corrupted_index_ = -1;
    return;
  }
  has_offline_cache_ = offline_store_.has_cached_bundle(user);
  ra::storage::LedgerLoadResult res =
      offline_store_.load_and_verify_ledger(user);
  if (res.corrupted) {
    ledger_corrupted_ = true;
    ledger_corrupted_index_ = res.corrupted_index;
    pending_sync_count_ = 0;
  } else {
    ledger_corrupted_ = false;
    ledger_corrupted_index_ = -1;
    pending_sync_count_ = static_cast<uint32_t>(res.entries.size());
  }
}

void RaEngine::tick(uint8_t *rdram, bool is_paused) {
  if (!initialized_ || !client_) {
    return;
  }

  // Drain async HTTP completions onto the game thread before running frame
  // evaluation. Drain async HTTP (and local synthetic) completions onto the
  // game thread before running frame evaluation.
  http_.drain_completions();
  enforce_casual_mode();

  step_boot_retries();
  step_auto_reconnect();
  step_sync_queue();
  step_bg_badge_prefetch();

  active_rdram_ = rdram;
  if (rdram && !is_paused && rc_client_is_game_loaded(client_)) {
    rc_client_do_frame(client_);
    invalidate_filtered_cache();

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

void RaEngine::login_with_password(const std::string &username,
                                   const std::string &password) {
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
  offline_active_ = false;
  auto_login_attempt_ = false;
  manual_offline_session_ = false;
  auto_reconnect_paused_auth_ = false;
  reconnect_backoff_count_ = 0;
  next_reconnect_probe_ms_ = 0;
  active_username_ = username;
  logging_in_ = true;
  last_error_.clear();
  rc_client_begin_login_with_password(client_, username.c_str(),
                                      password.c_str(), s_login_cb, this);
}

bool RaEngine::try_auto_login(const std::string &expected_username) {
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
  offline_active_ = false;
  auto_login_attempt_ = true;
  manual_offline_session_ = false;
  auto_reconnect_paused_auth_ = false;
  reconnect_backoff_count_ = 0;
  next_reconnect_probe_ms_ = 0;
  active_username_ = session.username;
  logging_in_ = true;
  last_error_.clear();
  rc_client_begin_login_with_token(client_, session.username.c_str(),
                                   session.token.c_str(), s_login_cb, this);
  return true;
}

bool RaEngine::start_offline_session() {
  if (!initialized_ || !client_ || !offline_enabled_ || logging_in_ ||
      loading_game_) {
    return false;
  }
  ra::storage::SavedSession session;
  if (!token_store_.load(session)) {
    last_error_ = "No saved RetroAchievements session found for offline play.";
    return false;
  }
  if (!offline_store_.has_cached_bundle(session.username)) {
    last_error_ = "No cached Banjo-Kazooie achievement set found. Sign in "
                  "online once first.";
    return false;
  }

  ++session_gen_;
  rc_client_unload_game(client_);
  active_challenges_.clear();
  progress_info_ = {};
  cached_rp_.clear();
  bg_badge_queue_.clear();
  pending_boot_retries_.clear();
  invalidate_filtered_cache();
  summary_dirty_ = true;
  syncing_ = false;
  sync_request_in_flight_ = false;
  sync_probe_in_flight_ = false;
  probe_is_manual_ = false;

  enforce_casual_mode();
  offline_active_ = true;
  disconnected_ = true;
  auto_login_attempt_ = true;
  manual_offline_session_ = true;
  auto_reconnect_paused_auth_ = false;
  reconnect_backoff_count_ = 0;
  next_reconnect_probe_ms_ = 0;
  active_username_ = session.username;
  logging_in_ = true;
  last_error_.clear();
  refresh_offline_status_cache();

  rc_client_begin_login_with_token(client_, session.username.c_str(),
                                   session.token.c_str(), s_login_cb, this);
  return true;
}

bool RaEngine::has_saved_session() const { return token_store_.has_session(); }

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
  ++session_gen_;
  rc_client_unload_game(client_);
  rc_client_logout(client_);
  token_store_.clear();
  active_challenges_.clear();
  progress_info_ = {};
  cached_rp_.clear();
  bg_badge_queue_.clear();
  pending_boot_retries_.clear();
  invalidate_filtered_cache();
  cached_summary_ = {};
  summary_dirty_ = true;
  active_username_.clear();
  loading_game_ = false;
  logging_in_ = false;
  disconnected_ = false;
  offline_active_ = false;
  auto_login_attempt_ = false;
  manual_offline_session_ = false;
  auto_reconnect_paused_auth_ = false;
  probe_is_manual_ = false;
  reconnect_backoff_count_ = 0;
  next_reconnect_probe_ms_ = 0;
  last_reconnect_probe_ms_ = 0;
  syncing_ = false;
  sync_request_in_flight_ = false;
  sync_probe_in_flight_ = false;
  ledger_corrupted_ = false;
  ledger_corrupted_index_ = -1;
  pending_sync_count_ = 0;
  has_offline_cache_ = false;
  last_error_.clear();

  RaUiEvent evt{};
  evt.type = RA_EVT_LOGGED_OUT;
  copy_cstr(evt.title, sizeof(evt.title), "Signed Out");
  copy_cstr(evt.description, sizeof(evt.description),
            "RetroAchievements session cleared.");
  push_event(evt);
}

void RaEngine::reload_game() {
  if (!initialized_ || !client_) {
    return;
  }
  const rc_client_user_t *user = rc_client_get_user_info(client_);
  if (!user) {
    return;
  }
  ++session_gen_;
  rc_client_unload_game(client_);
  active_challenges_.clear();
  progress_info_ = {};
  cached_rp_.clear();
  bg_badge_queue_.clear();
  pending_boot_retries_.clear();
  invalidate_filtered_cache();
  summary_dirty_ = true;
  syncing_ = false;
  sync_request_in_flight_ = false;
  sync_probe_in_flight_ = false;
  probe_is_manual_ = false;
  begin_load_banjo_game();
}

void RaEngine::clear_offline_ledger() {
  std::string user = current_username();
  if (!user.empty()) {
    offline_store_.clear_pending_ledger(user);
  }
  ledger_corrupted_ = false;
  ledger_corrupted_index_ = -1;
  pending_sync_count_ = 0;
  syncing_ = false;
  sync_request_in_flight_ = false;
  last_error_.clear();
}

bool RaEngine::sync_now() {
  if (!initialized_ || !client_ || !offline_enabled_) {
    return false;
  }
    if (logging_in_ || loading_game_ || syncing_) {
      return false;
    }
    if (sync_probe_in_flight_) {
      if (offline_active_ && !probe_is_manual_) {
        probe_is_manual_ = true;
        return true;
      }
      return false;
    }

    if (!offline_active_) {
      refresh_offline_status_cache();
      if (ledger_corrupted_) {
        RaUiEvent evt{};
        evt.type = RA_EVT_LEDGER_CORRUPTED;
        evt.id = static_cast<uint32_t>(
            ledger_corrupted_index_ >= 0 ? ledger_corrupted_index_ : 0);
        copy_cstr(evt.title, sizeof(evt.title), "Offline Ledger Corrupted");
        copy_cstr(
            evt.description, sizeof(evt.description),
            "Tampered or corrupted offline ledger — clear queue to recover.");
        push_event(evt);
        return false;
      }
      if (pending_sync_count_ == 0) {
        return false;
      }
      begin_sync_queue();
      return syncing_;
    }

    auto_reconnect_paused_auth_ = false;
    return start_reconnect_probe(true);
  }

  bool RaEngine::start_reconnect_probe(bool manual) {
    if (!initialized_ || !client_ || !offline_enabled_ || !offline_active_ ||
        sync_probe_in_flight_) {
      return false;
    }

    // Live reconnect probe from offline mode without tearing down active game
    // state.
    ra::storage::SavedSession session;
    if (!token_store_.load(session)) {
      if (manual) {
        last_error_ =
            "No saved RetroAchievements session available to reconnect.";
      }
      return false;
    }

    rc_api_login_request_t login_params{};
    login_params.username = session.username.c_str();
    login_params.api_token = session.token.c_str();

    rc_api_host_t host{
        api_host_override_.empty() ? nullptr : api_host_override_.c_str(),
        media_host_override_.empty() ? nullptr : media_host_override_.c_str()};
    rc_api_request_t req{};
    if (rc_api_init_login_request_hosted(&req, &login_params, &host) != RC_OK) {
      return false;
    }
    if (contains_hardcore_param(req.url, req.post_data)) {
      rc_api_destroy_request(&req);
      return false;
    }

    sync_probe_in_flight_ = true;
    probe_is_manual_ = manual;
    last_reconnect_probe_ms_ = s_get_time_ms(client_);
    const uint64_t gen = session_gen_;
    std::string url = req.url ? req.url : "";
    std::string post_data = req.post_data ? req.post_data : "";
    std::string content_type = req.content_type ? req.content_type : "";
    rc_api_destroy_request(&req);

    http_.enqueue(
        std::move(url), std::move(post_data), std::move(content_type),
        [this, gen, expected_user = session.username,
         saved_token = session.token](const ra::net::HttpResponse &resp) {
          const bool is_manual = probe_is_manual_;
          sync_probe_in_flight_ = false;
          probe_is_manual_ = false;
          if (gen != session_gen_) {
            return;
          }
          if (resp.status_code < 0) {
            uint64_t delay = reconnect_initial_ms_;
            uint32_t shift = std::min<uint32_t>(reconnect_backoff_count_, 10u);
            for (uint32_t i = 0; i < shift; ++i) {
              if (delay >= reconnect_max_ms_) {
                delay = reconnect_max_ms_;
                break;
              }
              delay = std::min<uint64_t>(delay * 2u, reconnect_max_ms_);
            }
            if (reconnect_backoff_count_ < 10u) {
              reconnect_backoff_count_++;
            }
            next_reconnect_probe_ms_ =
                client_ ? (s_get_time_ms(client_) + delay) : 0;

            if (is_manual) {
              last_error_ = "Still offline — unlocks remain queued.";
              RaUiEvent evt{};
              evt.type = RA_EVT_SERVER_ERROR;
              copy_cstr(evt.title, sizeof(evt.title), "Still Offline");
              copy_cstr(evt.description, sizeof(evt.description),
                        last_error_.c_str());
              push_event(evt);
            }
            return;
          }

          rc_api_server_response_t api_resp{};
          api_resp.body = resp.body.data();
          api_resp.body_length = resp.body.size();
          api_resp.http_status_code = resp.status_code;

          rc_api_login_response_t login_resp{};
          int rc = rc_api_process_login_server_response(&login_resp, &api_resp);
          if (resp.status_code == 200 && rc == RC_OK &&
              login_resp.response.succeeded) {
            std::string resolved_user =
                (login_resp.username && login_resp.username[0])
                    ? login_resp.username
                    : expected_user;
            std::string resolved_token =
                (login_resp.api_token && login_resp.api_token[0])
                    ? login_resp.api_token
                    : saved_token;

            token_store_.save(resolved_user, resolved_token);
            active_username_ = resolved_user;

            ra::storage::CachedProfile prof{};
            prof.username = resolved_user;
            prof.display_name =
                (login_resp.display_name && login_resp.display_name[0])
                    ? login_resp.display_name
                    : resolved_user;
            prof.score = login_resp.score;
            prof.score_softcore = login_resp.score_softcore;
            prof.cached_at = epoch_seconds_now();
            offline_store_.save_profile(prof);

            offline_active_ = false;
            disconnected_ = false;
            manual_offline_session_ = false;
            auto_reconnect_paused_auth_ = false;
            reconnect_backoff_count_ = 0;
            next_reconnect_probe_ms_ = 0;
            last_error_.clear();

            RaUiEvent evt{};
            evt.type = RA_EVT_RECONNECTED;
            copy_cstr(evt.title, sizeof(evt.title), "Reconnected");
            copy_cstr(evt.description, sizeof(evt.description),
                      "Online session restored.");
            push_event(evt);

            rc_api_destroy_login_response(&login_resp);
            start_live_start_session_after_reconnect(resolved_user,
                                                     resolved_token);
            queue_all_badges_for_offline_cache();
          } else {
            auto_reconnect_paused_auth_ = true;
            next_reconnect_probe_ms_ = 0;
            if (is_manual) {
              const char *err = login_resp.response.error_message;
              last_error_ = (err && err[0])
                                ? err
                                : "Unable to reconnect — please sign in again.";
              RaUiEvent evt{};
              evt.type = RA_EVT_SERVER_ERROR;
              copy_cstr(evt.title, sizeof(evt.title), "Reconnect Failed");
              copy_cstr(evt.description, sizeof(evt.description),
                        last_error_.c_str());
              push_event(evt);
            }
            rc_api_destroy_login_response(&login_resp);
          }
        });

    return true;
  }

  void RaEngine::enter_offline_fallback() {
    offline_active_ = true;
    disconnected_ = true;
    manual_offline_session_ = false;
    auto_reconnect_paused_auth_ = false;
    reconnect_backoff_count_ = 0;
    next_reconnect_probe_ms_ =
        client_ ? (s_get_time_ms(client_) + reconnect_initial_ms_) : 0;
  }

  void RaEngine::step_auto_reconnect() {
    if (!initialized_ || !client_ || !offline_enabled_ || !offline_active_ ||
        manual_offline_session_ || auto_reconnect_paused_auth_ || logging_in_ ||
        loading_game_ || sync_probe_in_flight_ || syncing_ ||
        !rc_client_is_game_loaded(client_)) {
      return;
    }
    rc_clock_t now = s_get_time_ms(client_);
    if (next_reconnect_probe_ms_ == 0) {
      next_reconnect_probe_ms_ = now + reconnect_initial_ms_;
      return;
    }
    if (now >= next_reconnect_probe_ms_) {
      start_reconnect_probe(false);
    }
  }

  void RaEngine::step_boot_retries() {
    if (!initialized_ || !client_ || pending_boot_retries_.empty()) {
      return;
    }
    rc_clock_t now = s_get_time_ms(client_);
    std::vector<PendingBootRetry> due;
    auto it = pending_boot_retries_.begin();
    while (it != pending_boot_retries_.end()) {
      if (it->due_ms <= now) {
        due.push_back(std::move(*it));
        it = pending_boot_retries_.erase(it);
      } else {
        ++it;
      }
    }
    for (auto &entry : due) {
      if (entry.gen != session_gen_ || !entry.callback) {
        continue;
      }
      if (offline_active_ && offline_enabled_) {
        std::string params;
        if (!entry.url.empty()) {
          size_t q = entry.url.find('?');
          if (q != std::string::npos && q + 1 < entry.url.size()) {
            params = entry.url.substr(q + 1);
          }
        }
        if (!entry.post_data.empty()) {
          if (!params.empty()) {
            params.push_back('&');
          }
          params += entry.post_data;
        }
        handle_offline_server_call(entry.api_name, params, entry.callback,
                                   entry.callback_data);
      } else {
        enqueue_online_server_call(
            std::move(entry.url), std::move(entry.post_data),
            std::move(entry.content_type), std::move(entry.api_name),
            std::move(entry.req_user), std::move(entry.ach_id_str),
            std::move(entry.game_hash), entry.gen, entry.callback,
            entry.callback_data, entry.next_attempt);
      }
    }
  }

  void RaEngine::start_live_start_session_after_reconnect(
      const std::string &username, const std::string &token) {
    rc_api_start_session_request_t params{};
    params.username = username.c_str();
    params.api_token = token.c_str();
    params.game_id = RA_BK_GAME_ID;
    params.game_hash = RA_BK_US_REV0_HASH;
    params.hardcore = 0;

    rc_api_host_t host{
        api_host_override_.empty() ? nullptr : api_host_override_.c_str(),
        media_host_override_.empty() ? nullptr : media_host_override_.c_str()};
    rc_api_request_t req{};
    if (rc_api_init_start_session_request_hosted(&req, &params, &host) !=
        RC_OK) {
      begin_sync_queue();
      return;
    }
    if (contains_hardcore_param(req.url, req.post_data)) {
      rc_api_destroy_request(&req);
      return;
    }

    const uint64_t gen = session_gen_;
    std::string url = req.url ? req.url : "";
    std::string post_data = req.post_data ? req.post_data : "";
    std::string content_type = req.content_type ? req.content_type : "";
    rc_api_destroy_request(&req);

    http_.enqueue(
        std::move(url), std::move(post_data), std::move(content_type),
        [this, gen, username](const ra::net::HttpResponse &resp) {
          if (gen != session_gen_ || offline_active_) {
            return;
          }
          if (resp.status_code == 200) {
            rc_api_server_response_t api_resp{};
            api_resp.body = resp.body.data();
            api_resp.body_length = resp.body.size();
            api_resp.http_status_code = resp.status_code;

            rc_api_start_session_response_t ss_resp{};
            if (rc_api_process_start_session_server_response(
                    &ss_resp, &api_resp) == RC_OK &&
                ss_resp.response.succeeded) {
              std::vector<ra::storage::UnlockRecord> confirmed;
              std::vector<uint32_t> confirmed_ids;
              for (uint32_t i = 0; i < ss_resp.num_unlocks; ++i) {
                confirmed.push_back(ra::storage::UnlockRecord{
                    ss_resp.unlocks[i].achievement_id,
                    static_cast<uint64_t>(ss_resp.unlocks[i].when)});
                confirmed_ids.push_back(ss_resp.unlocks[i].achievement_id);
              }
              for (uint32_t i = 0; i < ss_resp.num_hardcore_unlocks; ++i) {
                confirmed.push_back(ra::storage::UnlockRecord{
                    ss_resp.hardcore_unlocks[i].achievement_id,
                    static_cast<uint64_t>(ss_resp.hardcore_unlocks[i].when)});
                confirmed_ids.push_back(
                    ss_resp.hardcore_unlocks[i].achievement_id);
              }
              offline_store_.save_confirmed_unlocks(username, confirmed);
              offline_store_.remove_pending_ids(username, confirmed_ids);
              refresh_offline_status_cache();
              summary_dirty_ = true;
              invalidate_filtered_cache();
            }
            rc_api_destroy_start_session_response(&ss_resp);
          }
          begin_sync_queue();
        });
  }

  void RaEngine::begin_sync_queue() {
    if (!initialized_ || !client_ || offline_active_ || !offline_enabled_) {
      return;
    }
    std::string user = current_username();
    if (user.empty()) {
      return;
    }

    ra::storage::LedgerLoadResult res =
        offline_store_.load_and_verify_ledger(user);
    if (res.corrupted) {
      ledger_corrupted_ = true;
      ledger_corrupted_index_ = res.corrupted_index;
      pending_sync_count_ = 0;
      syncing_ = false;
      last_error_ = res.error_message;
      RaUiEvent evt{};
      evt.type = RA_EVT_LEDGER_CORRUPTED;
      evt.id = static_cast<uint32_t>(
          res.corrupted_index >= 0 ? res.corrupted_index : 0);
      copy_cstr(evt.title, sizeof(evt.title), "Offline Ledger Corrupted");
      copy_cstr(evt.description, sizeof(evt.description),
                res.error_message.c_str());
      push_event(evt);
      return;
    }

    ledger_corrupted_ = false;
    ledger_corrupted_index_ = -1;
    pending_sync_count_ = static_cast<uint32_t>(res.entries.size());
    if (res.entries.empty()) {
      syncing_ = false;
      return;
    }

    syncing_ = true;
    sync_consecutive_net_errors_ = 0;
    sync_synced_count_ = 0;
    sync_failed_count_ = 0;
    next_sync_time_ms_ = 0;
  }

  void RaEngine::step_sync_queue() {
    if (!syncing_ || sync_request_in_flight_ || offline_active_ || !client_ ||
        !initialized_) {
      return;
    }
    rc_clock_t now = s_get_time_ms(client_);
    if (next_sync_time_ms_ != 0 && now < next_sync_time_ms_) {
      return;
    }

    std::string user = current_username();
    if (user.empty()) {
      syncing_ = false;
      return;
    }

    std::string token;
    if (const rc_client_user_t *u = rc_client_get_user_info(client_)) {
      if (u->token && u->token[0]) {
        token = u->token;
      }
    }
    if (token.empty()) {
      ra::storage::SavedSession session;
      if (token_store_.load(session) && session.username == user) {
        token = session.token;
      }
    }
    if (token.empty()) {
      syncing_ = false;
      return;
    }

    ra::storage::LedgerLoadResult res =
        offline_store_.load_and_verify_ledger(user);
    if (res.corrupted) {
      ledger_corrupted_ = true;
      ledger_corrupted_index_ = res.corrupted_index;
      pending_sync_count_ = 0;
      syncing_ = false;
      last_error_ = res.error_message;
      RaUiEvent evt{};
      evt.type = RA_EVT_LEDGER_CORRUPTED;
      evt.id = static_cast<uint32_t>(
          res.corrupted_index >= 0 ? res.corrupted_index : 0);
      copy_cstr(evt.title, sizeof(evt.title), "Offline Ledger Corrupted");
      copy_cstr(evt.description, sizeof(evt.description),
                res.error_message.c_str());
      push_event(evt);
      return;
    }

    pending_sync_count_ = static_cast<uint32_t>(res.entries.size());
    if (res.entries.empty()) {
      syncing_ = false;
      RaUiEvent evt{};
      evt.type = RA_EVT_SYNC_COMPLETE;
      evt.unlocked_count = sync_synced_count_;
      evt.total_count = sync_synced_count_ + sync_failed_count_;
      copy_cstr(evt.title, sizeof(evt.title), "Offline Unlocks Synced");
      char msg[RA_MAX_DESC_LEN] = {};
      std::snprintf(msg, sizeof(msg), "Synced %u queued casual unlock(s).",
                    sync_synced_count_);
      copy_cstr(evt.description, sizeof(evt.description), msg);
      push_event(evt);
      return;
    }

    const ra::storage::PendingAwardEntry next = res.entries.front();

    rc_api_award_achievement_request_t params{};
    params.username = user.c_str();
    params.api_token = token.c_str();
    params.achievement_id = next.achievement_id;
    params.hardcore = 0; // Casual Mode only
    params.game_hash = next.game_hash.c_str();
    params.seconds_since_unlock = 0;

    rc_api_host_t host{
        api_host_override_.empty() ? nullptr : api_host_override_.c_str(),
        media_host_override_.empty() ? nullptr : media_host_override_.c_str()};
    rc_api_request_t req{};
    if (rc_api_init_award_achievement_request_hosted(&req, &params, &host) !=
        RC_OK) {
      syncing_ = false;
      return;
    }
    if (contains_hardcore_param(req.url, req.post_data)) {
      rc_api_destroy_request(&req);
      syncing_ = false;
      return;
    }

    sync_request_in_flight_ = true;
    const uint64_t gen = session_gen_;
    std::string url = req.url ? req.url : "";
    std::string post_data = req.post_data ? req.post_data : "";
    std::string content_type = req.content_type ? req.content_type : "";
    rc_api_destroy_request(&req);

    http_.enqueue(
        std::move(url), std::move(post_data), std::move(content_type),
        [this, gen, user, ach_id = next.achievement_id,
         unlocked_at = next.unlocked_at](const ra::net::HttpResponse &resp) {
          sync_request_in_flight_ = false;
          if (gen != session_gen_ || user != current_username() ||
              offline_active_) {
            return;
          }

          if (resp.status_code == 401 || resp.status_code == 403) {
            syncing_ = false;
            last_error_ = "RetroAchievements session expired — sign in again "
                          "to sync queued unlocks.";
            RaUiEvent evt{};
            evt.type = RA_EVT_SERVER_ERROR;
            evt.id = ach_id;
            copy_cstr(evt.title, sizeof(evt.title), "Sync Paused");
            copy_cstr(evt.description, sizeof(evt.description),
                      last_error_.c_str());
            push_event(evt);
            return;
          }

          if (resp.status_code < 0 || resp.status_code == 429 ||
              resp.status_code >= 500) {
            sync_consecutive_net_errors_++;
            if (sync_consecutive_net_errors_ >= 3) {
              syncing_ = false;
              last_error_ = "Network unavailable — queued unlocks preserved "
                            "for next sync.";
              RaUiEvent evt{};
              evt.type = RA_EVT_SERVER_ERROR;
              evt.id = ach_id;
              copy_cstr(evt.title, sizeof(evt.title), "Sync Paused");
              copy_cstr(evt.description, sizeof(evt.description),
                        last_error_.c_str());
              push_event(evt);
              return;
            }
            next_sync_time_ms_ =
                s_get_time_ms(client_) + 2000u * sync_consecutive_net_errors_;
            return;
          }

          rc_api_server_response_t api_resp{};
          api_resp.body = resp.body.data();
          api_resp.body_length = resp.body.size();
          api_resp.http_status_code = resp.status_code;

          rc_api_award_achievement_response_t award_resp{};
          int rc = rc_api_process_award_achievement_server_response(&award_resp,
                                                                    &api_resp);

          if (resp.status_code == 200 && rc == RC_OK &&
              award_resp.response.succeeded) {
            sync_consecutive_net_errors_ = 0;
            offline_store_.add_confirmed_unlock(user, ach_id, unlocked_at);
            offline_store_.remove_pending_ids(user, {ach_id});

            ra::storage::CachedProfile prof{};
            if (offline_store_.load_profile(user, prof)) {
              if (award_resp.new_player_score > 0) {
                prof.score = award_resp.new_player_score;
              }
              if (award_resp.new_player_score_softcore > 0) {
                prof.score_softcore = award_resp.new_player_score_softcore;
              }
              prof.cached_at = epoch_seconds_now();
              offline_store_.save_profile(prof);
            }

            sync_synced_count_++;
            refresh_offline_status_cache();

            if (pending_sync_count_ == 0 && !ledger_corrupted_) {
              syncing_ = false;
              RaUiEvent evt{};
              evt.type = RA_EVT_SYNC_COMPLETE;
              evt.unlocked_count = sync_synced_count_;
              evt.total_count = sync_synced_count_ + sync_failed_count_;
              copy_cstr(evt.title, sizeof(evt.title), "Offline Unlocks Synced");
              char msg[RA_MAX_DESC_LEN] = {};
              if (sync_failed_count_ > 0) {
                std::snprintf(msg, sizeof(msg),
                              "Synced %u queued unlock(s); %u quarantined.",
                              sync_synced_count_, sync_failed_count_);
              } else {
                std::snprintf(msg, sizeof(msg),
                              "Synced %u queued casual unlock(s).",
                              sync_synced_count_);
              }
              copy_cstr(evt.description, sizeof(evt.description), msg);
              push_event(evt);
            } else {
              next_sync_time_ms_ = s_get_time_ms(client_) + sync_pace_ms_;
            }
          } else if (is_auth_error_message(award_resp.response.error_message)) {
            syncing_ = false;
            last_error_ =
                award_resp.response.error_message
                    ? award_resp.response.error_message
                    : "Authentication required to sync offline unlocks.";
            RaUiEvent evt{};
            evt.type = RA_EVT_SERVER_ERROR;
            evt.id = ach_id;
            copy_cstr(evt.title, sizeof(evt.title), "Sync Paused");
            copy_cstr(evt.description, sizeof(evt.description),
                      last_error_.c_str());
            push_event(evt);
          } else {
            sync_consecutive_net_errors_ = 0;
            std::string reason =
                (award_resp.response.error_message &&
                 award_resp.response.error_message[0])
                    ? award_resp.response.error_message
                    : ("HTTP " + std::to_string(resp.status_code));
            bool quarantined = false;
            offline_store_.increment_entry_fail_count(
                user, ach_id, kMaxSyncFailuresPerEntry, reason, quarantined);
            if (quarantined) {
              sync_failed_count_++;
            }
            refresh_offline_status_cache();
            if (pending_sync_count_ == 0 && !ledger_corrupted_) {
              syncing_ = false;
              RaUiEvent evt{};
              evt.type = RA_EVT_SYNC_COMPLETE;
              evt.unlocked_count = sync_synced_count_;
              evt.total_count = sync_synced_count_ + sync_failed_count_;
              copy_cstr(evt.title, sizeof(evt.title), "Offline Sync Finished");
              char msg[RA_MAX_DESC_LEN] = {};
              std::snprintf(msg, sizeof(msg),
                            "Synced %u unlock(s); %u quarantined.",
                            sync_synced_count_, sync_failed_count_);
              copy_cstr(evt.description, sizeof(evt.description), msg);
              push_event(evt);
            } else {
              next_sync_time_ms_ =
                  s_get_time_ms(client_) + (quarantined ? 0 : sync_pace_ms_);
            }
          }

          rc_api_destroy_award_achievement_response(&award_resp);
        });
  }

  void RaEngine::queue_all_badges_for_offline_cache() {
    bg_badge_queue_.clear();
    if (!client_ || !rc_client_is_game_loaded(client_) || offline_active_ ||
        !offline_enabled_) {
      return;
    }

    int category = unofficial_enabled_
                       ? RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL
                       : RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE;
    rc_client_achievement_list_t *list = rc_client_create_achievement_list(
        client_, category, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    if (!list) {
      return;
    }

    for (uint32_t b = 0; b < list->num_buckets; ++b) {
      const rc_client_achievement_bucket_t &bucket = list->buckets[b];
      for (uint32_t i = 0; i < bucket.num_achievements; ++i) {
        const rc_client_achievement_t *ach = bucket.achievements[i];
        if (!ach) {
          continue;
        }
        for (int v = 0; v < 2; ++v) {
          bool locked = (v == 1);
          std::string key = make_ach_badge_key(ach, locked);
          if (key.empty()) {
            continue;
          }
          std::string url;
          const char *raw_url = locked ? ach->badge_locked_url : ach->badge_url;
          if (raw_url && raw_url[0]) {
            url = raw_url;
          } else {
            char buf[256] = {};
            int state = locked ? RC_CLIENT_ACHIEVEMENT_STATE_INACTIVE
                               : RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED;
            if (rc_client_achievement_get_image_url(ach, state, buf,
                                                    sizeof(buf)) == RC_OK) {
              url = buf;
            }
          }
          if (!url.empty()) {
            bg_badge_queue_.emplace_back(std::move(key),
                                         rewrite_media_url(url));
          }
        }
      }
    }

    rc_client_destroy_achievement_list(list);
  }

  void RaEngine::step_bg_badge_prefetch() {
    if (bg_badge_queue_.empty() || offline_active_ || !offline_enabled_ ||
        !client_) {
      return;
    }
    rc_clock_t now = s_get_time_ms(client_);
    if (last_bg_badge_ms_ != 0 &&
        (now - last_bg_badge_ms_) < kBgBadgeIntervalMs) {
      return;
    }
    for (int checked = 0; checked < 4 && !bg_badge_queue_.empty(); ++checked) {
      auto item = std::move(bg_badge_queue_.front());
      bg_badge_queue_.pop_front();
      if (badge_cache_.is_cached_on_disk(item.first)) {
        continue;
      }
      last_bg_badge_ms_ = now;
      badge_cache_.request_badge(item.first, item.second);
      return;
    }
  }

  void RaEngine::begin_load_banjo_game() {
    if (!client_ || loading_game_) {
      return;
    }
    enforce_casual_mode();
    loading_game_ = true;
    rc_client_begin_load_game(client_, RA_BK_US_REV0_HASH, s_load_game_cb,
                              this);
  }

  void RaEngine::on_login_complete(int result, const char *error_message) {
    logging_in_ = false;
    enforce_casual_mode();
    summary_dirty_ = true;
    invalidate_filtered_cache();

    if (result == RC_OK) {
      const rc_client_user_t *user = rc_client_get_user_info(client_);
      if (user && user->username && user->username[0]) {
        active_username_ = user->username;
      }
      if (!offline_active_ && user && user->username && user->token) {
        token_store_.save(user->username, user->token);
      }
      refresh_offline_status_cache();
      last_error_.clear();

      RaUiEvent evt{};
      evt.type = RA_EVT_LOGIN_OK;
      copy_cstr(evt.title, sizeof(evt.title),
                offline_active_ ? "Offline Mode (Casual)"
                                : "Signed In (Casual Mode)");
      if (user && user->display_name) {
        copy_cstr(evt.description, sizeof(evt.description), user->display_name);
      }
      push_event(evt);

      begin_load_banjo_game();
    } else {
      offline_active_ = false;
      last_error_ = (error_message && error_message[0]) ? error_message
                                                        : rc_error_str(result);
      // If token login failed due to invalid credentials/expired token, clear
      // bad token.
      if (result == RC_LOGIN_REQUIRED || result == RC_INVALID_CREDENTIALS ||
          result == RC_EXPIRED_TOKEN) {
        token_store_.clear();
      }
      refresh_offline_status_cache();
      RaUiEvent evt{};
      evt.type = RA_EVT_LOGIN_FAIL;
      copy_cstr(evt.title, sizeof(evt.title),
                "RetroAchievements Sign-In Failed");
      copy_cstr(evt.description, sizeof(evt.description), last_error_.c_str());
      push_event(evt);
    }
  }

  void RaEngine::on_load_game_complete(int result, const char *error_message) {
    loading_game_ = false;
    enforce_casual_mode();
    invalidate_filtered_cache();
    summary_dirty_ = true;

    if (result == RC_OK && rc_client_is_game_loaded(client_)) {
      const rc_client_game_t *game = rc_client_get_game_info(client_);
      rc_client_get_user_game_summary(client_, &cached_summary_);
      summary_dirty_ = false;
      const rc_client_user_game_summary_t &summary = cached_summary_;

      prefetch_game_badge();

      // Prefetch first page of achievement badges right away so the overlay
      // opens snappy.
      const auto &first_page = ensure_filtered_list(RA_FILTER_ALL);
      size_t prefetch_limit = std::min<size_t>(first_page.size(), 16);
      for (size_t i = 0; i < prefetch_limit; ++i) {
        const rc_client_achievement_t *ach =
            rc_client_get_achievement_info(client_, first_page[i].id);
        if (ach) {
          prefetch_badge_for_achievement(ach, first_page[i].unlocked == 0);
        }
      }

      if (!offline_active_) {
        queue_all_badges_for_offline_cache();
      }

      char rp_buf[RA_MAX_RP_LEN] = {};
      rc_client_get_rich_presence_message(client_, rp_buf, sizeof(rp_buf));
      cached_rp_ = rp_buf;

      refresh_offline_status_cache();

      RaUiEvent evt{};
      evt.type = offline_active_ ? RA_EVT_OFFLINE_LOADED : RA_EVT_GAME_LOADED;
      evt.id = game ? game->id : RA_BK_GAME_ID;
      evt.unlocked_count = summary.num_unlocked_achievements;
      evt.total_count = summary.num_core_achievements;
      evt.points = summary.points_core;
      copy_cstr(evt.title, sizeof(evt.title),
                game && game->title ? game->title : "Banjo-Kazooie");
      char desc[RA_MAX_DESC_LEN] = {};
      if (offline_active_) {
        std::snprintf(
            desc, sizeof(desc),
            "Offline Casual Mode • %u of %u unlocked (%u pending sync)",
            summary.num_unlocked_achievements, summary.num_core_achievements,
            pending_sync_count_);
      } else {
        std::snprintf(
            desc, sizeof(desc),
            "Casual Mode • %u of %u achievements unlocked (%u/%u pts)",
            summary.num_unlocked_achievements, summary.num_core_achievements,
            summary.points_unlocked, summary.points_core);
      }
      copy_cstr(evt.description, sizeof(evt.description), desc);
      std::string gkey = make_game_badge_key(game);
      copy_cstr(evt.badge_key, sizeof(evt.badge_key), gkey.c_str());
      push_event(evt);

      if (!offline_active_ && pending_sync_count_ > 0 && !ledger_corrupted_) {
        begin_sync_queue();
      }
    } else {
      last_error_ = (error_message && error_message[0]) ? error_message
                                                        : rc_error_str(result);
      RaUiEvent evt{};
      evt.type = RA_EVT_SERVER_ERROR;
      copy_cstr(evt.title, sizeof(evt.title), "Failed to Load Achievement Set");
      copy_cstr(evt.description, sizeof(evt.description), last_error_.c_str());
      push_event(evt);
    }
  }

  void RaEngine::on_client_event(const rc_client_event_t *event) {
    if (!event) {
      return;
    }

    switch (event->type) {
    case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED: {
      if (!event->achievement) {
        break;
      }
      const rc_client_achievement_t *ach = event->achievement;
      prefetch_badge_for_achievement(ach, false);
      invalidate_filtered_cache();
      summary_dirty_ = true;

      rc_client_get_user_game_summary(client_, &cached_summary_);
      summary_dirty_ = false;
      const rc_client_user_game_summary_t &summary = cached_summary_;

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
      summary_dirty_ = true;
      invalidate_filtered_cache();
      const rc_client_game_t *game = rc_client_get_game_info(client_);
      prefetch_game_badge();

      RaUiEvent evt{};
      evt.type = RA_EVT_GAME_COMPLETED;
      evt.id = game ? game->id : RA_BK_GAME_ID;
      copy_cstr(evt.title, sizeof(evt.title), "Set Completed! (Casual)");
      copy_cstr(evt.description, sizeof(evt.description),
                game && game->title ? game->title
                                    : "All Banjo-Kazooie achievements earned!");
      std::string gkey = make_game_badge_key(game);
      copy_cstr(evt.badge_key, sizeof(evt.badge_key), gkey.c_str());
      push_event(evt);
      break;
    }

    case RC_CLIENT_EVENT_SUBSET_COMPLETED: {
      summary_dirty_ = true;
      invalidate_filtered_cache();
      const rc_client_subset_t *sub = event->subset;
      RaUiEvent evt{};
      evt.type = RA_EVT_SUBSET_COMPLETED;
      evt.id = sub ? sub->id : 0;
      copy_cstr(evt.title, sizeof(evt.title), "Subset Completed! (Casual)");
      copy_cstr(evt.description, sizeof(evt.description),
                sub && sub->title ? sub->title
                                  : "All subset achievements earned!");
      push_event(evt);
      break;
    }

    case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW: {
      if (!event->achievement) {
        break;
      }
      const rc_client_achievement_t *ach = event->achievement;
      prefetch_badge_for_achievement(ach, false);
      std::string key = make_ach_badge_key(ach, false);

      auto it = std::find_if(
          active_challenges_.begin(), active_challenges_.end(),
          [&](const RaChallengeEntry &e) { return e.id == ach->id; });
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
      active_challenges_.erase(std::remove_if(active_challenges_.begin(),
                                              active_challenges_.end(),
                                              [&](const RaChallengeEntry &e) {
                                                return e.id == target_id;
                                              }),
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
      const rc_client_achievement_t *ach = event->achievement;
      prefetch_badge_for_achievement(ach, false);
      std::string key = make_ach_badge_key(ach, false);

      progress_info_.active = 1;
      progress_info_.id = ach->id;
      progress_info_.percent_x100 =
          static_cast<int32_t>(std::lround(ach->measured_percent * 100.0f));
      copy_cstr(progress_info_.title, sizeof(progress_info_.title), ach->title);
      copy_cstr(progress_info_.progress_text,
                sizeof(progress_info_.progress_text), ach->measured_progress);
      copy_cstr(progress_info_.badge_key, sizeof(progress_info_.badge_key),
                key.c_str());

      RaUiEvent evt{};
      evt.type =
          (event->type == RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW)
              ? RA_EVT_PROGRESS_SHOW
              : RA_EVT_PROGRESS_UPDATE;
      evt.id = ach->id;
      evt.percent_x100 = progress_info_.percent_x100;
      copy_cstr(evt.title, sizeof(evt.title), ach->title);
      copy_cstr(evt.progress_text, sizeof(evt.progress_text),
                ach->measured_progress);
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
      const char *msg =
          (event->server_error && event->server_error->error_message)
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

  std::string RaEngine::rewrite_media_url(const std::string &url) const {
    if (media_host_override_.empty() || url.empty()) {
      return url;
    }
    const std::string prefixes[] = {"https://media.retroachievements.org",
                                    "http://media.retroachievements.org"};
    for (const auto &p : prefixes) {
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

  void RaEngine::prefetch_badge_for_achievement(
      const rc_client_achievement_t *ach, bool locked_variant) {
    if (!ach) {
      return;
    }
    std::string key = make_ach_badge_key(ach, locked_variant);
    if (key.empty()) {
      return;
    }
    if (offline_active_) {
      // Offline: read from disk cache only; do not queue HTTP requests.
      badge_cache_.request_badge(key, "");
      return;
    }
    std::string url;
    const char *raw_url =
        locked_variant ? ach->badge_locked_url : ach->badge_url;
    if (raw_url && raw_url[0]) {
      url = raw_url;
    } else {
      char buf[256] = {};
      int state = locked_variant ? RC_CLIENT_ACHIEVEMENT_STATE_INACTIVE
                                 : RC_CLIENT_ACHIEVEMENT_STATE_UNLOCKED;
      if (rc_client_achievement_get_image_url(ach, state, buf, sizeof(buf)) ==
          RC_OK) {
        url = buf;
      }
    }
    badge_cache_.request_badge(key, rewrite_media_url(url));
  }

  void RaEngine::prefetch_game_badge() {
    if (!client_) {
      return;
    }
    const rc_client_game_t *game = rc_client_get_game_info(client_);
    if (!game) {
      return;
    }
    std::string key = make_game_badge_key(game);
    if (key.empty()) {
      return;
    }
    if (offline_active_) {
      badge_cache_.request_badge(key, "");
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

  void RaEngine::push_event(const RaUiEvent &evt) {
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
    snap.active_challenge_count =
        static_cast<int32_t>(active_challenges_.size());
    snap.progress_active = progress_info_.active;

    snap.offline_enabled = offline_enabled_ ? 1 : 0;
    snap.offline_active = offline_active_ ? 1 : 0;
    snap.has_offline_cache = has_offline_cache_ ? 1 : 0;
    snap.syncing = syncing_ ? 1 : 0;
    snap.pending_sync_count = pending_sync_count_;
    snap.ledger_corrupted = ledger_corrupted_ ? 1 : 0;
    snap.ledger_corrupted_index = ledger_corrupted_index_;

    copy_cstr(snap.user_agent, sizeof(snap.user_agent), user_agent_.c_str());
    copy_cstr(snap.last_error, sizeof(snap.last_error), last_error_.c_str());

    if (!client_) {
      return snap;
    }

    const rc_client_user_t *user = rc_client_get_user_info(client_);
    if (user) {
      snap.logged_in = 1;
      snap.user_score_softcore = user->score_softcore;
      copy_cstr(snap.username, sizeof(snap.username),
                (user->display_name && user->display_name[0])
                    ? user->display_name
                    : user->username);
    }

    if (rc_client_is_game_loaded(client_)) {
      snap.game_loaded = 1;
      const rc_client_game_t *game = rc_client_get_game_info(client_);
      if (game) {
        snap.game_id = game->id;
        copy_cstr(snap.game_title, sizeof(snap.game_title), game->title);
        std::string gkey = make_game_badge_key(game);
        copy_cstr(snap.game_badge_key, sizeof(snap.game_badge_key),
                  gkey.c_str());
      }
      if (summary_dirty_) {
        rc_client_get_user_game_summary(client_, &cached_summary_);
        summary_dirty_ = false;
      }
      snap.num_core = cached_summary_.num_core_achievements;
      snap.num_unlocked = cached_summary_.num_unlocked_achievements;
      snap.points_core = cached_summary_.points_core;
      snap.points_unlocked = cached_summary_.points_unlocked;
      snap.is_beaten = (cached_summary_.beaten_time != 0) ? 1 : 0;
      snap.is_completed = (cached_summary_.completed_time != 0) ? 1 : 0;
      copy_cstr(snap.rich_presence, sizeof(snap.rich_presence),
                cached_rp_.c_str());
    } else {
      snap.game_id = RA_BK_GAME_ID;
      copy_cstr(snap.game_title, sizeof(snap.game_title), "Banjo-Kazooie");
    }

    return snap;
  }

  bool RaEngine::poll_event(RaUiEvent & out_event) {
    if (event_queue_.empty()) {
      out_event = {};
      return false;
    }
    out_event = event_queue_.front();
    event_queue_.pop_front();
    return true;
  }

  std::vector<RaAchievementEntry> RaEngine::build_filtered_list(
      int32_t filter) {
    std::vector<RaAchievementEntry> entries;
    if (!client_ || !rc_client_is_game_loaded(client_)) {
      return entries;
    }

    int category = unofficial_enabled_
                       ? RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE_AND_UNOFFICIAL
                       : RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE;
    rc_client_achievement_list_t *list = rc_client_create_achievement_list(
        client_, category, RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_LOCK_STATE);
    if (!list) {
      return entries;
    }

    for (uint32_t b = 0; b < list->num_buckets; ++b) {
      const rc_client_achievement_bucket_t &bucket = list->buckets[b];
      for (uint32_t i = 0; i < bucket.num_achievements; ++i) {
        const rc_client_achievement_t *ach = bucket.achievements[i];
        if (!ach) {
          continue;
        }
        const bool is_unlocked =
            (ach->unlocked != RC_CLIENT_ACHIEVEMENT_UNLOCKED_NONE);
        const bool is_active =
            (ach->state == RC_CLIENT_ACHIEVEMENT_STATE_ACTIVE);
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
        e.percent_x100 =
            static_cast<int32_t>(std::lround(ach->measured_percent * 100.0f));
        e.unlock_time_lo = static_cast<uint32_t>(ach->unlock_time);
        copy_cstr(e.title, sizeof(e.title), ach->title);
        copy_cstr(e.description, sizeof(e.description), ach->description);
        copy_cstr(e.measured_progress, sizeof(e.measured_progress),
                  ach->measured_progress);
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

  void RaEngine::invalidate_filtered_cache() {
    filter_cache_valid_ = false;
    cached_filter_ = -1;
    cached_filtered_entries_.clear();
  }

  const std::vector<RaAchievementEntry> &RaEngine::ensure_filtered_list(
      int32_t filter) {
    if (!filter_cache_valid_ || cached_filter_ != filter) {
      cached_filtered_entries_ = build_filtered_list(filter);
      cached_filter_ = filter;
      filter_cache_valid_ = true;
    }
    return cached_filtered_entries_;
  }

  int32_t RaEngine::get_filtered_achievement_count(int32_t filter) {
    return static_cast<int32_t>(ensure_filtered_list(filter).size());
  }

  bool RaEngine::get_filtered_achievement(int32_t filter, int32_t index,
                                          RaAchievementEntry &out_entry) {
    if (index < 0) {
      return false;
    }
    const auto &entries = ensure_filtered_list(filter);
    if (static_cast<size_t>(index) >= entries.size()) {
      return false;
    }
    out_entry = entries[static_cast<size_t>(index)];

    if (client_) {
      const rc_client_achievement_t *ach =
          rc_client_get_achievement_info(client_, out_entry.id);
      if (ach) {
        prefetch_badge_for_achievement(ach, out_entry.unlocked == 0);
      }
    }
    return true;
  }

  bool RaEngine::get_challenge(int32_t index, RaChallengeEntry &out_entry) {
    if (index < 0 || static_cast<size_t>(index) >= active_challenges_.size()) {
      return false;
    }
    out_entry = active_challenges_[static_cast<size_t>(index)];
    return true;
  }

  RaProgressInfo RaEngine::get_progress() { return progress_info_; }

  RaBadgeFetchResult RaEngine::fetch_badge_rgba32(const std::string &badge_key,
                                                  uint8_t *dst_rgba32) {
    return badge_cache_.try_copy_rgba32(badge_key, dst_rgba32);
  }

  uint32_t RC_CCONV RaEngine::s_read_memory(uint32_t address, uint8_t *buffer,
                                            uint32_t num_bytes,
                                            rc_client_t *client) {
    auto *self = static_cast<RaEngine *>(rc_client_get_userdata(client));
    if (!self || !self->active_rdram_ || !buffer || num_bytes == 0) {
      return 0;
    }
    if (address >= kN64RdramSize || num_bytes > kN64RdramSize - address) {
      return 0;
    }
    // Direct word-swapped RDRAM copy matching Mupen64Plus/RetroArch layout
    // expected by N64 RA sets.
    std::memcpy(buffer, self->active_rdram_ + address, num_bytes);
    return num_bytes;
  }

  void RaEngine::handle_offline_server_call(
      const std::string &api_name, const std::string &params,
      rc_client_server_callback_t callback, void *callback_data) {
    const uint64_t gen = session_gen_;
    std::string req_user = extract_form_param(params, "u");
    std::string user = !req_user.empty() ? req_user : current_username();

    ra::net::HttpResponse resp{};
    resp.status_code = 400;
    resp.body = "{\"Success\":false,\"Error\":\"Offline cache unavailable.\"}";

    if (api_name == "login2") {
      ra::storage::SavedSession session;
      ra::storage::CachedProfile prof{};
      if (token_store_.load(session) && !session.username.empty() &&
          offline_store_.has_cached_bundle(session.username)) {
        offline_store_.load_profile(session.username, prof);
        resp.status_code = 200;
        resp.body = ra::storage::OfflineStore::build_offline_login_json(
            session.username, session.token, prof);
      }
    } else if (api_name == "achievementsets") {
      std::string cached_sets;
      if (!user.empty() &&
          offline_store_.load_achievement_sets(user, cached_sets)) {
        resp.status_code = 200;
        resp.body = std::move(cached_sets);
      }
    } else if (api_name == "startsession") {
      std::vector<ra::storage::UnlockRecord> confirmed;
      offline_store_.load_confirmed_unlocks(user, confirmed);

      ra::storage::LedgerLoadResult ledger =
          offline_store_.load_and_verify_ledger(user);
      std::vector<ra::storage::PendingAwardEntry> pending;
      if (ledger.corrupted) {
        ledger_corrupted_ = true;
        ledger_corrupted_index_ = ledger.corrupted_index;
        pending_sync_count_ = 0;
        last_error_ = ledger.error_message;
        RaUiEvent evt{};
        evt.type = RA_EVT_LEDGER_CORRUPTED;
        evt.id = static_cast<uint32_t>(
            ledger.corrupted_index >= 0 ? ledger.corrupted_index : 0);
        copy_cstr(evt.title, sizeof(evt.title), "Offline Ledger Corrupted");
        copy_cstr(evt.description, sizeof(evt.description),
                  ledger.error_message.c_str());
        push_event(evt);
      } else {
        pending = std::move(ledger.entries);
        pending_sync_count_ = static_cast<uint32_t>(pending.size());
      }

      resp.status_code = 200;
      resp.body = ra::storage::OfflineStore::build_start_session_json(
          confirmed, pending, epoch_seconds_now());
    } else if (api_name == "ping") {
      resp.status_code = 200;
      resp.body = "{\"Success\":true}";
    } else if (api_name == "awardachievement") {
      uint32_t ach_id = static_cast<uint32_t>(
          std::strtoul(extract_form_param(params, "a").c_str(), nullptr, 10));
      std::string game_hash = extract_form_param(params, "m");
      if (game_hash.empty()) {
        game_hash = RA_BK_US_REV0_HASH;
      }
      std::string h_str = extract_form_param(params, "h");
      int32_t hardcore = (h_str == "1") ? 1 : 0;

      uint32_t prev_pending = offline_store_.get_pending_count(user);
      std::string err;
      if (offline_store_.append_pending_unlock(
              user, ach_id, game_hash, hardcore, epoch_seconds_now(), err)) {
        uint32_t new_pending = offline_store_.get_pending_count(user);
        pending_sync_count_ = new_pending;

        ra::storage::CachedProfile prof{};
        offline_store_.load_profile(user, prof);
        if (new_pending > prev_pending && client_) {
          if (const rc_client_achievement_t *ach =
                  rc_client_get_achievement_info(client_, ach_id)) {
            prof.score_softcore += ach->points;
            prof.cached_at = epoch_seconds_now();
            offline_store_.save_profile(prof);
          }
        }
        uint32_t remaining = 0;
        if (client_) {
          rc_client_user_game_summary_t summary{};
          rc_client_get_user_game_summary(client_, &summary);
          if (summary.num_core_achievements >
              summary.num_unlocked_achievements) {
            remaining = summary.num_core_achievements -
                        summary.num_unlocked_achievements;
          }
        }
        resp.status_code = 200;
        resp.body = ra::storage::OfflineStore::build_offline_award_json(
            ach_id, prof.score, prof.score_softcore, remaining);

        if (!manual_offline_session_ && !auto_reconnect_paused_auth_ &&
            client_) {
          rc_clock_t now = s_get_time_ms(client_);
          uint64_t cooldown = std::min<uint64_t>(reconnect_initial_ms_, 2000u);
          if (last_reconnect_probe_ms_ == 0 ||
              (now - last_reconnect_probe_ms_) >= cooldown) {
            next_reconnect_probe_ms_ = now;
          }
        }
      } else {
        ledger_corrupted_ = true;
        last_error_ = err;
        resp.status_code = 400;
        resp.body =
            "{\"Success\":false,\"Error\":\"Offline ledger write failed.\"}";
      }
    }

    http_.enqueue_local(std::move(resp), [this, gen, callback, callback_data](
                                             const ra::net::HttpResponse &r) {
      if (!callback || gen != session_gen_) {
        return;
      }
      rc_api_server_response_t api_resp{};
      api_resp.body = r.body.data();
      api_resp.body_length = r.body.size();
      api_resp.http_status_code = r.status_code;
      callback(&api_resp, callback_data);
    });
  }

  void RC_CCONV RaEngine::s_server_call(
      const rc_api_request_t *request, rc_client_server_callback_t callback,
      void *callback_data, rc_client_t *client) {
    auto *self = static_cast<RaEngine *>(rc_client_get_userdata(client));
    if (!self || !request || !request->url) {
      if (callback) {
        rc_api_server_response_t resp{};
        resp.http_status_code = RC_API_SERVER_RESPONSE_CLIENT_ERROR;
        callback(&resp, callback_data);
      }
      return;
    }

    // Casual Mode enforcement guard: refuse any request attempting hardcore
    // mode (h=1).
    if (rc_client_get_hardcore_enabled(client) != 0 ||
        contains_hardcore_param(request->url, request->post_data)) {
      if (callback) {
        static constexpr const char kBlockedMsg[] =
            "{\"Success\":false,\"Error\":\"Hardcore requests are disabled "
            "(Casual Mode only).\"}";
        rc_api_server_response_t resp{};
        resp.http_status_code = 403;
        resp.body = kBlockedMsg;
        resp.body_length = sizeof(kBlockedMsg) - 1;
        callback(&resp, callback_data);
      }
      return;
    }

    std::string params = combine_request_params(request);
    std::string api_name = extract_form_param(params, "r");

    if (self->offline_active_ && self->offline_enabled_) {
      self->handle_offline_server_call(api_name, params, callback,
                                       callback_data);
      return;
    }

    std::string url = request->url;
    std::string post_data = request->post_data ? request->post_data : "";
    std::string content_type =
        request->content_type ? request->content_type : "";
    std::string req_user = extract_form_param(params, "u");
    std::string ach_id_str = extract_form_param(params, "a");
    std::string game_hash = extract_form_param(params, "m");
    const uint64_t gen = self->session_gen_;

    self->enqueue_online_server_call(
        std::move(url), std::move(post_data), std::move(content_type),
        std::move(api_name), std::move(req_user), std::move(ach_id_str),
        std::move(game_hash), gen, callback, callback_data, 1);
      }

      void RaEngine::enqueue_online_server_call(
          std::string url, std::string post_data, std::string content_type,
          std::string api_name, std::string req_user, std::string ach_id_str,
          std::string game_hash, uint64_t gen,
          rc_client_server_callback_t callback, void *callback_data,
          int attempt) {
    http_.enqueue(
        url, post_data, content_type,
        [this, gen, url, post_data, content_type, api_name, req_user,
         ach_id_str, game_hash, callback, callback_data,
         attempt](const ra::net::HttpResponse &http_resp) {
          if (!callback || gen != session_gen_) {
            return;
          }

          if (http_resp.status_code < 0 &&
              (api_name == "login2" || api_name == "achievementsets" ||
               api_name == "startsession") &&
              attempt < max_boot_attempts_ && !offline_active_) {
            PendingBootRetry retry;
            retry.url = url;
            retry.post_data = post_data;
            retry.content_type = content_type;
            retry.api_name = api_name;
            retry.req_user = req_user;
            retry.ach_id_str = ach_id_str;
            retry.game_hash = game_hash;
            retry.gen = gen;
            retry.callback = callback;
            retry.callback_data = callback_data;
            retry.next_attempt = attempt + 1;
            retry.due_ms =
                (client_ ? s_get_time_ms(client_) : 0) + boot_retry_delay_ms_;
            pending_boot_retries_.push_back(std::move(retry));
            return;
          }

          // Online response inspection + transport-error offline fallback
          if (api_name == "login2") {
            if (http_resp.status_code == 200) {
              rc_api_server_response_t tmp_resp{http_resp.body.data(),
                                                http_resp.body.size(), 200};
              rc_api_login_response_t login_resp{};
              if (rc_api_process_login_server_response(&login_resp,
                                                       &tmp_resp) == RC_OK &&
                  login_resp.response.succeeded) {
                std::string uname =
                    (login_resp.username && login_resp.username[0])
                        ? login_resp.username
                        : req_user;
                active_username_ = uname;

                ra::storage::CachedProfile prof{};
                prof.username = uname;
                prof.display_name =
                    (login_resp.display_name && login_resp.display_name[0])
                        ? login_resp.display_name
                        : uname;
                prof.score = login_resp.score;
                prof.score_softcore = login_resp.score_softcore;
                prof.cached_at = epoch_seconds_now();
                offline_store_.save_profile(prof);
                refresh_offline_status_cache();
              }
              rc_api_destroy_login_response(&login_resp);
            } else if (http_resp.status_code < 0 && offline_enabled_ &&
                       auto_login_attempt_) {
              ra::storage::SavedSession saved;
              if (token_store_.load(saved) &&
                  (req_user.empty() || req_user == saved.username) &&
                  offline_store_.has_cached_bundle(saved.username)) {
                    ra::storage::CachedProfile prof{};
                    offline_store_.load_profile(saved.username, prof);
                    enter_offline_fallback();
                    active_username_ = saved.username;
                    refresh_offline_status_cache();

                    std::string body =
                        ra::storage::OfflineStore::build_offline_login_json(
                            saved.username, saved.token, prof);
                    rc_api_server_response_t api_resp{body.data(), body.size(),
                                                      200};
                    callback(&api_resp, callback_data);
                    return;
                  }
            }
            } else if (api_name == "achievementsets") {
              std::string user =
                  !current_username().empty() ? current_username() : req_user;
              if (http_resp.status_code == 200) {
                rc_api_server_response_t tmp_resp{http_resp.body.data(),
                                                  http_resp.body.size(), 200};
                rc_api_fetch_game_sets_response_t sets_resp{};
                if (rc_api_process_fetch_game_sets_server_response(
                        &sets_resp, &tmp_resp) == RC_OK &&
                    sets_resp.response.succeeded && !user.empty()) {
                  offline_store_.save_achievement_sets(user, http_resp.body);
                  refresh_offline_status_cache();
                }
                rc_api_destroy_fetch_game_sets_response(&sets_resp);
            } else if (http_resp.status_code < 0 && offline_enabled_ &&
                       !user.empty()) {
              std::string cached_sets;
                if (offline_store_.load_achievement_sets(user, cached_sets)) {
                  enter_offline_fallback();
                  rc_api_server_response_t api_resp{cached_sets.data(),
                                                    cached_sets.size(), 200};
                  callback(&api_resp, callback_data);
                  return;
                }
              }
            } else if (api_name == "startsession") {
              std::string user =
                  !current_username().empty() ? current_username() : req_user;
              if (http_resp.status_code == 200 && !user.empty()) {
                rc_api_server_response_t tmp_resp{http_resp.body.data(),
                                                  http_resp.body.size(), 200};
                rc_api_start_session_response_t ss_resp{};
                if (rc_api_process_start_session_server_response(
                        &ss_resp, &tmp_resp) == RC_OK &&
                    ss_resp.response.succeeded) {
                  std::vector<ra::storage::UnlockRecord> confirmed;
                  std::vector<uint32_t> confirmed_ids;
                  for (uint32_t i = 0; i < ss_resp.num_unlocks; ++i) {
                    confirmed.push_back(ra::storage::UnlockRecord{
                        ss_resp.unlocks[i].achievement_id,
                        static_cast<uint64_t>(ss_resp.unlocks[i].when)});
                    confirmed_ids.push_back(ss_resp.unlocks[i].achievement_id);
                  }
                  for (uint32_t i = 0; i < ss_resp.num_hardcore_unlocks; ++i) {
                    confirmed.push_back(ra::storage::UnlockRecord{
                        ss_resp.hardcore_unlocks[i].achievement_id,
                        static_cast<uint64_t>(
                            ss_resp.hardcore_unlocks[i].when)});
                    confirmed_ids.push_back(
                        ss_resp.hardcore_unlocks[i].achievement_id);
                  }
                  offline_store_.save_confirmed_unlocks(user, confirmed);
                  summary_dirty_ = true;
                  invalidate_filtered_cache();

                  ra::storage::LedgerLoadResult ledger =
                  offline_store_.load_and_verify_ledger(user);
                  if (ledger.corrupted) {
                    ledger_corrupted_ = true;
                    ledger_corrupted_index_ = ledger.corrupted_index;
                    pending_sync_count_ = 0;
                    last_error_ = ledger.error_message;
                    RaUiEvent evt{};
                    evt.type = RA_EVT_LEDGER_CORRUPTED;
                    evt.id = static_cast<uint32_t>(ledger.corrupted_index >= 0
                                                       ? ledger.corrupted_index
                                                       : 0);
                    copy_cstr(evt.title, sizeof(evt.title),
                              "Offline Ledger Corrupted");
                    copy_cstr(evt.description, sizeof(evt.description),
                              ledger.error_message.c_str());
                    push_event(evt);
                  } else if (!ledger.entries.empty()) {
                    offline_store_.remove_pending_ids(user, confirmed_ids);
                    ra::storage::LedgerLoadResult remaining =
                        offline_store_.load_and_verify_ledger(user);
                    ledger_corrupted_ = false;
                    ledger_corrupted_index_ = -1;
                    pending_sync_count_ =
                        static_cast<uint32_t>(remaining.entries.size());

                    if (!remaining.entries.empty()) {
                      std::string merged_json =
                          ra::storage::OfflineStore::build_start_session_json(
                              confirmed, remaining.entries,
                              ss_resp.server_now > 0
                                  ? static_cast<uint64_t>(ss_resp.server_now)
                                  : epoch_seconds_now());
                      rc_api_destroy_start_session_response(&ss_resp);
                      rc_api_server_response_t api_resp{
                          merged_json.data(), merged_json.size(), 200};
                      callback(&api_resp, callback_data);
                      return;
                    }
                  }
                }
                rc_api_destroy_start_session_response(&ss_resp);
            } else if (http_resp.status_code < 0 && offline_enabled_ &&
                       !user.empty() &&
                       offline_store_.has_cached_bundle(user)) {
                         enter_offline_fallback();
                         std::vector<ra::storage::UnlockRecord> confirmed;
                         offline_store_.load_confirmed_unlocks(user, confirmed);
                         ra::storage::LedgerLoadResult ledger =
                         offline_store_.load_and_verify_ledger(user);
                         std::vector<ra::storage::PendingAwardEntry> pending;
                         if (!ledger.corrupted) {
                           pending = std::move(ledger.entries);
                           pending_sync_count_ =
                               static_cast<uint32_t>(pending.size());
                         }
                         std::string body = ra::storage::OfflineStore::
                             build_start_session_json(confirmed, pending,
                                                      epoch_seconds_now());
                         rc_api_server_response_t api_resp{body.data(),
                                                           body.size(), 200};
                         callback(&api_resp, callback_data);
                         return;
                       }
            } else if (api_name == "awardachievement") {
              std::string user =
                  !current_username().empty() ? current_username() : req_user;
              uint32_t ach_id = static_cast<uint32_t>(
                  std::strtoul(ach_id_str.c_str(), nullptr, 10));
              if (http_resp.status_code == 200 && !user.empty() &&
                  ach_id != 0) {
                rc_api_server_response_t tmp_resp{http_resp.body.data(),
                                                  http_resp.body.size(), 200};
                rc_api_award_achievement_response_t award_resp{};
                if (rc_api_process_award_achievement_server_response(
                        &award_resp, &tmp_resp) == RC_OK &&
                    award_resp.response.succeeded) {
                  offline_store_.add_confirmed_unlock(user, ach_id,
                                                      epoch_seconds_now());
                  offline_store_.remove_pending_ids(user, {ach_id});

                  ra::storage::CachedProfile prof{};
                    if (offline_store_.load_profile(user, prof)) {
                      if (award_resp.new_player_score > 0) {
                        prof.score = award_resp.new_player_score;
                      }
                      if (award_resp.new_player_score_softcore > 0) {
                        prof.score_softcore =
                            award_resp.new_player_score_softcore;
                      }
                      prof.cached_at = epoch_seconds_now();
                      offline_store_.save_profile(prof);
                    }
                    refresh_offline_status_cache();
                    summary_dirty_ = true;
                    invalidate_filtered_cache();
                  }
                  rc_api_destroy_award_achievement_response(&award_resp);
              } else if (http_resp.status_code < 0 && offline_enabled_ &&
                         !user.empty() && ach_id != 0) {
                std::string err;
                std::string hash =
                    game_hash.empty() ? RA_BK_US_REV0_HASH : game_hash;
              if (!offline_store_.append_pending_unlock(
                      user, ach_id, hash, 0, epoch_seconds_now(), err)) {
                  ledger_corrupted_ = true;
                  last_error_ = err;
              }
              refresh_offline_status_cache();
              }
            }

            rc_api_server_response_t api_resp{};
            api_resp.body = http_resp.body.data();
            api_resp.body_length = http_resp.body.size();
            api_resp.http_status_code =
                (http_resp.status_code < 0)
                    ? RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR
                    : http_resp.status_code;
            callback(&api_resp, callback_data);
          });
  }

  void RC_CCONV RaEngine::s_event_handler(const rc_client_event_t *event,
                                          rc_client_t *client) {
          auto *self = static_cast<RaEngine *>(rc_client_get_userdata(client));
          if (self) {
            self->on_client_event(event);
          }
  }

  void RC_CCONV RaEngine::s_log_message(const char *message,
                                        const rc_client_t *client) {
          (void)client;
          if (message) {
            std::fprintf(stderr, "[BanjoRecompRA] %s\n", message);
          }
  }

  rc_clock_t RC_CCONV RaEngine::s_get_time_ms(const rc_client_t *client) {
          (void)client;
          using namespace std::chrono;
          return static_cast<rc_clock_t>(
              duration_cast<milliseconds>(
                  steady_clock::now().time_since_epoch())
                  .count());
  }

  void RC_CCONV RaEngine::s_login_cb(int result, const char *error_message,
                                     rc_client_t *client, void *userdata) {
          (void)client;
          auto *self = static_cast<RaEngine *>(userdata);
          if (self) {
            self->on_login_complete(result, error_message);
          }
  }

  void RC_CCONV RaEngine::s_load_game_cb(int result, const char *error_message,
                                         rc_client_t *client, void *userdata) {
          (void)client;
          auto *self = static_cast<RaEngine *>(userdata);
          if (self) {
            self->on_load_game_complete(result, error_message);
          }
  }

      } // namespace ra
