#include "keyboard_input.hpp"
#include "ra_engine.hpp"
#include "ra_ipc.h"
#include "recomp_abi.hpp"

#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

namespace {

// Compile-time verification that MIPS32 and host struct offsets match
// byte-for-byte.
static_assert(offsetof(RaStatusSnapshot, logged_in) == 0);
static_assert(offsetof(RaStatusSnapshot, offline_enabled) == 76);
static_assert(offsetof(RaStatusSnapshot, username) == 104);
static_assert(offsetof(RaStatusSnapshot, game_title) == 168);
static_assert(offsetof(RaStatusSnapshot, rich_presence) == 264);
static_assert(offsetof(RaStatusSnapshot, user_agent) == 520);
static_assert(offsetof(RaStatusSnapshot, last_error) == 648);
static_assert(offsetof(RaStatusSnapshot, game_badge_key) == 840);
static_assert(sizeof(RaStatusSnapshot) == 872);

static_assert(offsetof(RaUiEvent, type) == 0);
static_assert(offsetof(RaUiEvent, title) == 36);
static_assert(offsetof(RaUiEvent, description) == 132);
static_assert(offsetof(RaUiEvent, progress_text) == 388);
static_assert(offsetof(RaUiEvent, badge_key) == 420);
static_assert(sizeof(RaUiEvent) == 452);

static_assert(offsetof(RaAchievementEntry, id) == 0);
static_assert(offsetof(RaAchievementEntry, title) == 36);
static_assert(offsetof(RaAchievementEntry, description) == 132);
static_assert(offsetof(RaAchievementEntry, measured_progress) == 388);
static_assert(offsetof(RaAchievementEntry, badge_key) == 420);
static_assert(offsetof(RaAchievementEntry, badge_locked_key) == 452);
static_assert(sizeof(RaAchievementEntry) == 484);

static_assert(offsetof(RaChallengeEntry, id) == 0);
static_assert(offsetof(RaChallengeEntry, title) == 4);
static_assert(offsetof(RaChallengeEntry, badge_key) == 100);
static_assert(sizeof(RaChallengeEntry) == 132);

static_assert(offsetof(RaProgressInfo, active) == 0);
static_assert(offsetof(RaProgressInfo, title) == 12);
static_assert(offsetof(RaProgressInfo, progress_text) == 108);
static_assert(offsetof(RaProgressInfo, badge_key) == 140);
static_assert(sizeof(RaProgressInfo) == 172);

std::mutex g_engine_mutex;
std::unique_ptr<ra::RaEngine> g_engine;

ra::RaEngine &engine_instance() {
  if (!g_engine) {
    g_engine = std::make_unique<ra::RaEngine>();
  }
  return *g_engine;
}

bool is_loopback_http_url(const char *s) {
  return s && std::strncmp(s, "http://127.0.0.1:", 17) == 0;
}

void write_status_to_mips(uint8_t *rdram, uint32_t base,
                          const RaStatusSnapshot &s) {
  using namespace ra::abi;
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, logged_in),
                 s.logged_in);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, logging_in),
                 s.logging_in);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, game_loaded),
                 s.game_loaded);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, loading_game),
                 s.loading_game);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, disconnected),
                 s.disconnected);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, hardcore_enabled),
                 s.hardcore_enabled);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, encore_enabled),
                 s.encore_enabled);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, unofficial_enabled),
                 s.unofficial_enabled);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, pending_events),
                 s.pending_events);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, user_score_softcore),
                 s.user_score_softcore);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, game_id), s.game_id);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, num_core),
                 s.num_core);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, num_unlocked),
                 s.num_unlocked);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, points_core),
                 s.points_core);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, points_unlocked),
                 s.points_unlocked);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, is_beaten),
                 s.is_beaten);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, is_completed),
                 s.is_completed);
  write_mips_i32(rdram,
                 base + offsetof(RaStatusSnapshot, active_challenge_count),
                 s.active_challenge_count);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, progress_active),
                 s.progress_active);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, offline_enabled),
                 s.offline_enabled);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, offline_active),
                 s.offline_active);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, has_offline_cache),
                 s.has_offline_cache);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, syncing), s.syncing);
  write_mips_u32(rdram, base + offsetof(RaStatusSnapshot, pending_sync_count),
                 s.pending_sync_count);
  write_mips_i32(rdram, base + offsetof(RaStatusSnapshot, ledger_corrupted),
                 s.ledger_corrupted);
  write_mips_i32(rdram,
                 base + offsetof(RaStatusSnapshot, ledger_corrupted_index),
                 s.ledger_corrupted_index);
  write_mips_string(rdram, base + offsetof(RaStatusSnapshot, username),
                    sizeof(s.username), s.username);
  write_mips_string(rdram, base + offsetof(RaStatusSnapshot, game_title),
                    sizeof(s.game_title), s.game_title);
  write_mips_string(rdram, base + offsetof(RaStatusSnapshot, rich_presence),
                    sizeof(s.rich_presence), s.rich_presence);
  write_mips_string(rdram, base + offsetof(RaStatusSnapshot, user_agent),
                    sizeof(s.user_agent), s.user_agent);
  write_mips_string(rdram, base + offsetof(RaStatusSnapshot, last_error),
                    sizeof(s.last_error), s.last_error);
  write_mips_string(rdram, base + offsetof(RaStatusSnapshot, game_badge_key),
                    sizeof(s.game_badge_key), s.game_badge_key);
}

void write_event_to_mips(uint8_t *rdram, uint32_t base, const RaUiEvent &e) {
  using namespace ra::abi;
  write_mips_i32(rdram, base + offsetof(RaUiEvent, type), e.type);
  write_mips_u32(rdram, base + offsetof(RaUiEvent, id), e.id);
  write_mips_u32(rdram, base + offsetof(RaUiEvent, points), e.points);
  write_mips_i32(rdram, base + offsetof(RaUiEvent, category), e.category);
  write_mips_i32(rdram, base + offsetof(RaUiEvent, ach_type), e.ach_type);
  write_mips_i32(rdram, base + offsetof(RaUiEvent, rarity_x100), e.rarity_x100);
  write_mips_i32(rdram, base + offsetof(RaUiEvent, percent_x100),
                 e.percent_x100);
  write_mips_u32(rdram, base + offsetof(RaUiEvent, unlocked_count),
                 e.unlocked_count);
  write_mips_u32(rdram, base + offsetof(RaUiEvent, total_count), e.total_count);
  write_mips_string(rdram, base + offsetof(RaUiEvent, title), sizeof(e.title),
                    e.title);
  write_mips_string(rdram, base + offsetof(RaUiEvent, description),
                    sizeof(e.description), e.description);
  write_mips_string(rdram, base + offsetof(RaUiEvent, progress_text),
                    sizeof(e.progress_text), e.progress_text);
  write_mips_string(rdram, base + offsetof(RaUiEvent, badge_key),
                    sizeof(e.badge_key), e.badge_key);
}

void write_achievement_to_mips(uint8_t *rdram, uint32_t base,
                               const RaAchievementEntry &a) {
  using namespace ra::abi;
  write_mips_u32(rdram, base + offsetof(RaAchievementEntry, id), a.id);
  write_mips_u32(rdram, base + offsetof(RaAchievementEntry, points), a.points);
  write_mips_i32(rdram, base + offsetof(RaAchievementEntry, state), a.state);
  write_mips_i32(rdram, base + offsetof(RaAchievementEntry, category),
                 a.category);
  write_mips_i32(rdram, base + offsetof(RaAchievementEntry, ach_type),
                 a.ach_type);
  write_mips_i32(rdram, base + offsetof(RaAchievementEntry, unlocked),
                 a.unlocked);
  write_mips_i32(rdram, base + offsetof(RaAchievementEntry, rarity_x100),
                 a.rarity_x100);
  write_mips_i32(rdram, base + offsetof(RaAchievementEntry, percent_x100),
                 a.percent_x100);
  write_mips_u32(rdram, base + offsetof(RaAchievementEntry, unlock_time_lo),
                 a.unlock_time_lo);
  write_mips_string(rdram, base + offsetof(RaAchievementEntry, title),
                    sizeof(a.title), a.title);
  write_mips_string(rdram, base + offsetof(RaAchievementEntry, description),
                    sizeof(a.description), a.description);
  write_mips_string(rdram,
                    base + offsetof(RaAchievementEntry, measured_progress),
                    sizeof(a.measured_progress), a.measured_progress);
  write_mips_string(rdram, base + offsetof(RaAchievementEntry, badge_key),
                    sizeof(a.badge_key), a.badge_key);
  write_mips_string(rdram,
                    base + offsetof(RaAchievementEntry, badge_locked_key),
                    sizeof(a.badge_locked_key), a.badge_locked_key);
}

void write_challenge_to_mips(uint8_t *rdram, uint32_t base,
                             const RaChallengeEntry &c) {
  using namespace ra::abi;
  write_mips_u32(rdram, base + offsetof(RaChallengeEntry, id), c.id);
  write_mips_string(rdram, base + offsetof(RaChallengeEntry, title),
                    sizeof(c.title), c.title);
  write_mips_string(rdram, base + offsetof(RaChallengeEntry, badge_key),
                    sizeof(c.badge_key), c.badge_key);
}

void write_progress_to_mips(uint8_t *rdram, uint32_t base,
                            const RaProgressInfo &p) {
  using namespace ra::abi;
  write_mips_i32(rdram, base + offsetof(RaProgressInfo, active), p.active);
  write_mips_u32(rdram, base + offsetof(RaProgressInfo, id), p.id);
  write_mips_i32(rdram, base + offsetof(RaProgressInfo, percent_x100),
                 p.percent_x100);
  write_mips_string(rdram, base + offsetof(RaProgressInfo, title),
                    sizeof(p.title), p.title);
  write_mips_string(rdram, base + offsetof(RaProgressInfo, progress_text),
                    sizeof(p.progress_text), p.progress_text);
  write_mips_string(rdram, base + offsetof(RaProgressInfo, badge_key),
                    sizeof(p.badge_key), p.badge_key);
}

} // namespace

extern "C" {

RA_EXT_EXPORT uint32_t recomp_api_version = 1;

RA_EXT_EXPORT void ra_ext_init(uint8_t *rdram, recomp_context *ctx) {
  uint32_t data_dir_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  std::string data_dir = ra::abi::read_mips_string(rdram, data_dir_ptr, 1024);

  const char *test_api_host = std::getenv("BANJO_RA_TEST_API_HOST");
  const char *test_media_host = std::getenv("BANJO_RA_TEST_MEDIA_HOST");
  std::string api_override =
      is_loopback_http_url(test_api_host) ? test_api_host : "";
  std::string media_override =
      is_loopback_http_url(test_media_host) ? test_media_host : "";

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  bool ok = engine_instance().init(data_dir, api_override, media_override);
  ra::abi::ret_s32(ctx, ok ? 1 : 0);
}

RA_EXT_EXPORT void ra_ext_shutdown(uint8_t *rdram, recomp_context *ctx) {
  (void)rdram;
  (void)ctx;
  ra::shutdown_keyboard_input();
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  if (g_engine) {
    g_engine->shutdown();
    g_engine.reset();
  }
}

RA_EXT_EXPORT void ra_ext_set_options(uint8_t *rdram, recomp_context *ctx) {
  int32_t encore_mode = ra::abi::arg_s32<0>(rdram, ctx);
  int32_t unofficial = ra::abi::arg_s32<1>(rdram, ctx);
  int32_t debug_log = ra::abi::arg_s32<2>(rdram, ctx);
  int32_t offline_enabled = ra::abi::arg_s32<3>(rdram, ctx);

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  engine_instance().set_options(encore_mode != 0, unofficial != 0,
                                debug_log != 0, offline_enabled != 0);
}

RA_EXT_EXPORT void ra_ext_tick(uint8_t *rdram, recomp_context *ctx) {
  int32_t is_paused = ra::abi::arg_s32<0>(rdram, ctx);

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  engine_instance().tick(rdram, is_paused != 0);
}

RA_EXT_EXPORT void ra_ext_login_password(uint8_t *rdram, recomp_context *ctx) {
  uint32_t user_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  uint32_t pass_ptr = ra::abi::arg_ptr<1>(rdram, ctx);
  std::string username = ra::abi::read_mips_string(rdram, user_ptr, 256);
  std::string password = ra::abi::read_mips_string(rdram, pass_ptr, 256);

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  engine_instance().login_with_password(username, password);
}

RA_EXT_EXPORT void ra_ext_auto_login(uint8_t *rdram, recomp_context *ctx) {
  uint32_t user_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  std::string expected_user = ra::abi::read_mips_string(rdram, user_ptr, 256);

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  bool started = engine_instance().try_auto_login(expected_user);
  ra::abi::ret_s32(ctx, started ? 1 : 0);
}

RA_EXT_EXPORT void ra_ext_has_saved_session(uint8_t *rdram,
                                            recomp_context *ctx) {
  (void)rdram;
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  ra::abi::ret_s32(ctx, engine_instance().has_saved_session() ? 1 : 0);
}

RA_EXT_EXPORT void ra_ext_get_saved_username(uint8_t *rdram,
                                             recomp_context *ctx) {
  uint32_t out_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  int32_t cap = ra::abi::arg_s32<1>(rdram, ctx);

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  std::string user = engine_instance().get_saved_username();
  if (out_ptr != 0 && cap > 0) {
    ra::abi::write_mips_string(rdram, out_ptr, static_cast<size_t>(cap),
                               user.c_str());
  }
  ra::abi::ret_s32(ctx, user.empty() ? 0 : 1);
}

RA_EXT_EXPORT void ra_ext_logout(uint8_t *rdram, recomp_context *ctx) {
  (void)rdram;
  (void)ctx;
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  engine_instance().logout();
}

RA_EXT_EXPORT void ra_ext_reload_game(uint8_t *rdram, recomp_context *ctx) {
  (void)rdram;
  (void)ctx;
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  engine_instance().reload_game();
}

RA_EXT_EXPORT void ra_ext_get_status(uint8_t *rdram, recomp_context *ctx) {
  uint32_t out_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  if (!rdram || out_ptr == 0) {
    return;
  }

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  RaStatusSnapshot snap = engine_instance().get_status();
  write_status_to_mips(rdram, out_ptr, snap);
}

RA_EXT_EXPORT void ra_ext_poll_event(uint8_t *rdram, recomp_context *ctx) {
  uint32_t out_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  if (!rdram || out_ptr == 0) {
    ra::abi::ret_s32(ctx, 0);
    return;
  }

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  RaUiEvent evt{};
  if (engine_instance().poll_event(evt)) {
    write_event_to_mips(rdram, out_ptr, evt);
    ra::abi::ret_s32(ctx, 1);
  } else {
    ra::abi::ret_s32(ctx, 0);
  }
}

RA_EXT_EXPORT void ra_ext_get_achievement_count(uint8_t *rdram,
                                                recomp_context *ctx) {
  int32_t filter = ra::abi::arg_s32<0>(rdram, ctx);

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  ra::abi::ret_s32(ctx,
                   engine_instance().get_filtered_achievement_count(filter));
}

RA_EXT_EXPORT void ra_ext_get_achievement(uint8_t *rdram, recomp_context *ctx) {
  int32_t filter = ra::abi::arg_s32<0>(rdram, ctx);
  int32_t index = ra::abi::arg_s32<1>(rdram, ctx);
  uint32_t out_ptr = ra::abi::arg_ptr<2>(rdram, ctx);

  if (!rdram || out_ptr == 0) {
    ra::abi::ret_s32(ctx, 0);
    return;
  }

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  RaAchievementEntry entry{};
  if (engine_instance().get_filtered_achievement(filter, index, entry)) {
    write_achievement_to_mips(rdram, out_ptr, entry);
    ra::abi::ret_s32(ctx, 1);
  } else {
    ra::abi::ret_s32(ctx, 0);
  }
}

RA_EXT_EXPORT void ra_ext_get_challenge(uint8_t *rdram, recomp_context *ctx) {
  int32_t index = ra::abi::arg_s32<0>(rdram, ctx);
  uint32_t out_ptr = ra::abi::arg_ptr<1>(rdram, ctx);

  if (!rdram || out_ptr == 0) {
    ra::abi::ret_s32(ctx, 0);
    return;
  }

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  RaChallengeEntry entry{};
  if (engine_instance().get_challenge(index, entry)) {
    write_challenge_to_mips(rdram, out_ptr, entry);
    ra::abi::ret_s32(ctx, 1);
  } else {
    ra::abi::ret_s32(ctx, 0);
  }
}

RA_EXT_EXPORT void ra_ext_get_progress(uint8_t *rdram, recomp_context *ctx) {
  uint32_t out_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  if (!rdram || out_ptr == 0) {
    ra::abi::ret_s32(ctx, 0);
    return;
  }

  std::lock_guard<std::mutex> lk(g_engine_mutex);
  RaProgressInfo info = engine_instance().get_progress();
  write_progress_to_mips(rdram, out_ptr, info);
  ra::abi::ret_s32(ctx, info.active ? 1 : 0);
}

RA_EXT_EXPORT void ra_ext_fetch_badge_rgba32(uint8_t *rdram,
                                             recomp_context *ctx) {
  uint32_t key_ptr = ra::abi::arg_ptr<0>(rdram, ctx);
  uint32_t dst_ptr = ra::abi::arg_ptr<1>(rdram, ctx);

  if (!rdram || key_ptr == 0 || dst_ptr == 0) {
    ra::abi::ret_s32(ctx, RA_BADGE_FETCH_FAILED);
    return;
  }

  std::string key =
      ra::abi::read_mips_string(rdram, key_ptr, RA_MAX_BADGE_KEY_LEN);
  std::array<uint8_t, RA_BADGE_RGBA_BYTES> rgba{};

  RaBadgeFetchResult res;
  {
    std::lock_guard<std::mutex> lk(g_engine_mutex);
    res = engine_instance().fetch_badge_rgba32(key, rgba.data());
  }

  if (res == RA_BADGE_FETCH_READY) {
    ra::abi::write_mips_bytes(rdram, dst_ptr, rgba.data(), RA_BADGE_RGBA_BYTES);
  }
  ra::abi::ret_s32(ctx, static_cast<int32_t>(res));
}

RA_EXT_EXPORT void ra_ext_sync_now(uint8_t *rdram, recomp_context *ctx) {
  (void)rdram;
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  ra::abi::ret_s32(ctx, engine_instance().sync_now() ? 1 : 0);
}

RA_EXT_EXPORT void ra_ext_start_offline_session(uint8_t *rdram,
                                                recomp_context *ctx) {
  (void)rdram;
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  ra::abi::ret_s32(ctx, engine_instance().start_offline_session() ? 1 : 0);
}

RA_EXT_EXPORT void ra_ext_clear_offline_ledger(uint8_t *rdram,
                                               recomp_context *ctx) {
  (void)rdram;
  (void)ctx;
  std::lock_guard<std::mutex> lk(g_engine_mutex);
  engine_instance().clear_offline_ledger();
}

RA_EXT_EXPORT void ra_ext_consume_enter_press(uint8_t *rdram,
                                              recomp_context *ctx) {
  int32_t armed = ra::abi::arg_s32<0>(rdram, ctx);
  bool pressed = ra::consume_enter_press(armed != 0);
  ra::abi::ret_s32(ctx, pressed ? 1 : 0);
}

} // extern "C"
