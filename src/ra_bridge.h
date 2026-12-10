#ifndef __RA_BRIDGE_H__
#define __RA_BRIDGE_H__

#include "modding.h"
#include "ra_ipc.h"

RECOMP_IMPORT(".", ra_i32 ra_ext_init(const char *data_dir));
RECOMP_IMPORT(".", void ra_ext_shutdown(void));
RECOMP_IMPORT(".", void ra_ext_set_options(ra_i32 encore_mode,
                                           ra_i32 unofficial_enabled,
                                           ra_i32 debug_logging,
                                           ra_i32 offline_enabled));
RECOMP_IMPORT(".", void ra_ext_tick(ra_i32 is_paused));

RECOMP_IMPORT(".", void ra_ext_login_password(const char *username,
                                              const char *password));
RECOMP_IMPORT(".", ra_i32 ra_ext_auto_login(const char *expected_username));
RECOMP_IMPORT(".", ra_i32 ra_ext_has_saved_session(void));
RECOMP_IMPORT(".",
              ra_i32 ra_ext_get_saved_username(char *out_buf, ra_i32 buf_size));
RECOMP_IMPORT(".", void ra_ext_logout(void));
RECOMP_IMPORT(".", void ra_ext_reload_game(void));
RECOMP_IMPORT(".", ra_i32 ra_ext_sync_now(void));
RECOMP_IMPORT(".", ra_i32 ra_ext_start_offline_session(void));
RECOMP_IMPORT(".", void ra_ext_clear_offline_ledger(void));

RECOMP_IMPORT(".", void ra_ext_get_status(RaStatusSnapshot *out_status));
RECOMP_IMPORT(".", ra_i32 ra_ext_poll_event(RaUiEvent *out_event));

RECOMP_IMPORT(".", ra_i32 ra_ext_get_achievement_count(ra_i32 filter));
RECOMP_IMPORT(".",
              ra_i32 ra_ext_get_achievement(ra_i32 filter, ra_i32 index,
                                            RaAchievementEntry *out_entry));
RECOMP_IMPORT(".", ra_i32 ra_ext_get_challenge(ra_i32 index,
                                               RaChallengeEntry *out_entry));
RECOMP_IMPORT(".", ra_i32 ra_ext_get_progress(RaProgressInfo *out_progress));
RECOMP_IMPORT(".", ra_i32 ra_ext_fetch_badge_rgba32(const char *badge_key,
                                                    void *dst_rgba32));
RECOMP_IMPORT(".", ra_i32 ra_ext_consume_enter_press(ra_i32 armed));

#endif /* __RA_BRIDGE_H__ */
